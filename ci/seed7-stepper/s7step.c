/********************************************************************/
/*                                                                  */
/*  s7step.c      Step tracer for the Seed7 interpreter.            */
/*                                                                  */
/*  Not part of upstream Seed7. apply.py (next to this file)        */
/*  copies it into seed7/src, #includes it at the end of exec.c,    */
/*  hooks it into exec_call and exec_lambda and adds the options    */
/*  below to s7.                                                    */
/*                                                                  */
/*  s7 -y [max:]trace.jsonl [-Y /prefix/] [-W from:count[:stop]]    */
/*     prog.sd7 args...                                             */
/*                                                                  */
/*  Records every executed line of the traced source files (the    */
/*  main file and all files whose path starts with the -Y prefix).  */
/*  A step is a line about to be executed, the return from a        */
/*  traced function, or an exception leaving one.                   */
/*                                                                  */
/*  trace.jsonl.bin gets one little-endian 32-bit word per event,   */
/*  for every step (at most max steps, default 5000000):            */
/*    tag = word >> 29                                              */
/*    0 step, 1 return, 2 exception: file << 20 | line in the       */
/*      low 29 bits (file: index of a "file" event)                 */
/*    3 call: function id (of a "fn" event) in the low 29 bits      */
/*    4 pop: the function of the last call has finished             */
/*                                                                  */
/*  trace.jsonl gets JSON events, one per line:                     */
/*    {"t":"file","id":N,"path":"...","src":"source text"}          */
/*    {"t":"fn","id":N,"name":"fact","f":file,"l":line,             */
/*     "vars":[["n","in","integer"],["r","result",...],...]}        */
/*    (kinds: in, inout, result, local)                             */
/*    {"t":"s","n":step,"c":[[frame,var,value],...],"rv":value}     */
/*    {"t":"x","n":step,"x":"RANGE_ERROR"}                          */
/*    {"t":"end","steps":N,"limit":false,"from":a,"to":b}           */
/*                                                                  */
/*  "s" events are written only for the steps of the window         */
/*  (-W, default 0:20000). frame is the index in the call stack     */
/*  (0 = the outermost traced function) and var the index in the    */
/*  "vars" of its function. "c" lists the variables whose value     */
/*  changed since they were last written; at the first step of the  */
/*  window all variables of the shown frames (the innermost         */
/*  S7STEP_SHOWN_FRAMES) are written. "rv" is the result of a       */
/*  return step. With ":stop" tracing ends after the window.        */
/*                                                                  */
/*  Values: a JSON number for an integer that a double holds        */
/*  exactly, otherwise an array starting with a tag:                */
/*    ["I","digits"] other integer, ["s","text",len] string (len    */
/*    only if truncated), ["c","x"] char, ["e","TRUE"] enumeration  */
/*    literal, ["f","1.5"] float, ["a",min,len,[...]] array,        */
/*    ["h",size,[[key,data],...]] hash, ["r",type,[[field,value],   */
/*    ...]] struct, ["S",[...],size] set, ["p",id,value] reference  */
/*    or interface, ["?","category"] anything else, ["~"] nested    */
/*    too deep. Only the first S7STEP_MAX_ELEMS elements of an      */
/*    array, hash or set are written. A change of an array or hash  */
/*    can be written as ["d",len,[[position,element],...]]: the     */
/*    old value, cut to len, with the elements at these positions   */
/*    (0-based, in the order written above) replaced or added.      */
/*                                                                  */
/********************************************************************/

#include "limits.h"

#ifdef __EMSCRIPTEN__
#include "emscripten.h"
#endif

#define S7STEP_DEFAULT_MAX_STEPS 5000000
#define S7STEP_DEFAULT_WINDOW    20000
#define S7STEP_SHOWN_FRAMES      24   /* values are kept for the innermost frames only */
#define S7STEP_MAX_STR           300  /* characters of a string shown */
#define S7STEP_MAX_ELEMS         400  /* elements of an array/hash/set shown */
#define S7STEP_MAX_DEPTH         6    /* nesting of shown values */
#define S7STEP_MAX_FILES         4096 /* Seed7 file numbers */
#define S7STEP_MAX_TRACED_FILES  511  /* fits into 9 bits */
#define S7STEP_MAX_LINE          0xFFFFF

#define S7STEP_TAG_STEP 0
#define S7STEP_TAG_RET  1
#define S7STEP_TAG_EXC  2
#define S7STEP_TAG_CALL 3
#define S7STEP_TAG_POP  4

#define S7STEP_PARAM  0
#define S7STEP_RESULT 1
#define S7STEP_LOCAL  2
#define S7STEP_IS_PARAM(O) (CATEGORY_OF_OBJ(O) == VALUEPARAMOBJECT || \
                            CATEGORY_OF_OBJ(O) == REFPARAMOBJECT)

typedef struct {
    char *mem;
    size_t len;
    size_t cap;
  } s7stepBufType;

typedef uint64Type s7stepHashType;

typedef struct {
    boolType written;
    s7stepHashType hash;        /* of the whole value */
    char tag;                   /* 'a' array or 'h' hash: elemHash is valid */
    intType minIdx;
    memSizeType length;         /* of the array or hash (not only the shown part) */
    memSizeType numElems;       /* shown elements, at most S7STEP_MAX_ELEMS */
    s7stepHashType *elemHash;
  } s7stepVarStateType;

typedef struct {
    const_blockType block;
    unsigned int funcId;
    listType backupParams;      /* values of an older activation of the same block */
    listType backupLocals;
    objectType backupResult;
    unsigned int numVars;
    objectType *formals;        /* param, result and local objects, in display order */
    unsigned char *kind;        /* S7STEP_PARAM, S7STEP_RESULT or S7STEP_LOCAL */
    unsigned int *pos;          /* position in block->params or block->local_vars */
    s7stepVarStateType *state;  /* what was last written for each variable */
    unsigned int declFile;
    unsigned int declLine;
    unsigned int lastFile;      /* traced file index of the last step, 0 = none yet */
    unsigned int lastLine;
    objectType anchor;          /* statement that produced the last step */
  } s7stepFrameType;

typedef struct {
    const_blockType block;
    unsigned int id;
  } s7stepFuncType;

static boolType s7step_active = FALSE;
static FILE *s7step_out = NULL;
static FILE *s7step_bin = NULL;
static char *s7step_prefix = NULL;
static unsigned long s7step_maxSteps = S7STEP_DEFAULT_MAX_STEPS;
static unsigned long s7step_winFrom = 0;
static unsigned long s7step_winTo = S7STEP_DEFAULT_WINDOW;
static boolType s7step_stopAfterWindow = FALSE;
static unsigned long s7step_steps = 0;
static boolType s7step_limitHit = FALSE;
static boolType s7step_exceptionShown = FALSE;
static boolType s7step_finished = FALSE;
static s7stepFrameType *s7step_frames = NULL;
static unsigned int s7step_depth = 0;
static unsigned int s7step_capacity = 0;
static short s7step_fileIndex[S7STEP_MAX_FILES]; /* 0 unknown, -1 not traced, else index */
static unsigned int s7step_numTracedFiles = 0;
static s7stepFuncType *s7step_funcs = NULL;      /* open addressing on the block pointer */
static unsigned int s7step_funcsSize = 0;
static unsigned int s7step_numFuncs = 0;
static s7stepBufType s7step_line = {NULL, 0, 0};
static s7stepBufType s7step_val = {NULL, 0, 0};
static s7stepHashType *s7step_elemHash = NULL;          /* scratch, S7STEP_MAX_ELEMS */
static const_hashElemType *s7step_elemPtr = NULL;       /* scratch, S7STEP_MAX_ELEMS */



/* ---------- small helpers ---------- */

static void s7step_reserve (s7stepBufType *buf, size_t extra)

  {
    size_t newCap;
    char *newMem;

  /* s7step_reserve */
    if (buf->len + extra + 1 > buf->cap) {
      newCap = buf->cap == 0 ? 4096 : buf->cap;
      while (buf->len + extra + 1 > newCap) {
        newCap *= 2;
      } /* while */
      newMem = (char *) realloc(buf->mem, newCap);
      if (newMem == NULL) {
        s7step_active = FALSE;
        return;
      } /* if */
      buf->mem = newMem;
      buf->cap = newCap;
    } /* if */
  } /* s7step_reserve */



static void s7step_put (s7stepBufType *buf, const char *text, size_t len)

  { /* s7step_put */
    s7step_reserve(buf, len);
    if (buf->len + len + 1 <= buf->cap) {
      memcpy(&buf->mem[buf->len], text, len);
      buf->len += len;
      buf->mem[buf->len] = '\0';
    } /* if */
  } /* s7step_put */



static void s7step_puts (s7stepBufType *buf, const char *text)

  { /* s7step_puts */
    s7step_put(buf, text, strlen(text));
  } /* s7step_puts */



static void s7step_putUnsigned (s7stepBufType *buf, unsigned long number)

  {
    char digits[32];

  /* s7step_putUnsigned */
    sprintf(digits, "%lu", number);
    s7step_puts(buf, digits);
  } /* s7step_putUnsigned */



static void s7step_putUtf8Char (s7stepBufType *buf, charType ch)

  {
    char enc[8];
    size_t len;

  /* s7step_putUtf8Char */
    if (ch >= 0x110000 || (ch >= 0xD800 && ch <= 0xDFFF)) {
      ch = 0xFFFD;
    } /* if */
    if (ch < 0x80) {
      enc[0] = (char) ch;
      len = 1;
    } else if (ch < 0x800) {
      enc[0] = (char) (0xC0 | (ch >> 6));
      enc[1] = (char) (0x80 | (ch & 0x3F));
      len = 2;
    } else if (ch < 0x10000) {
      enc[0] = (char) (0xE0 | (ch >> 12));
      enc[1] = (char) (0x80 | ((ch >> 6) & 0x3F));
      enc[2] = (char) (0x80 | (ch & 0x3F));
      len = 3;
    } else {
      enc[0] = (char) (0xF0 | (ch >> 18));
      enc[1] = (char) (0x80 | ((ch >> 12) & 0x3F));
      enc[2] = (char) (0x80 | ((ch >> 6) & 0x3F));
      enc[3] = (char) (0x80 | (ch & 0x3F));
      len = 4;
    } /* if */
    s7step_put(buf, enc, len);
  } /* s7step_putUtf8Char */



/* JSON string body (without quotes) of one character */
static void s7step_putJsonChar (s7stepBufType *buf, charType ch)

  {
    char esc[8];

  /* s7step_putJsonChar */
    if (ch == '"' || ch == '\\') {
      esc[0] = '\\';
      esc[1] = (char) ch;
      s7step_put(buf, esc, 2);
    } else if (ch == '\n') {
      s7step_put(buf, "\\n", 2);
    } else if (ch == '\t') {
      s7step_put(buf, "\\t", 2);
    } else if (ch == '\r') {
      s7step_put(buf, "\\r", 2);
    } else if (ch < 0x20 || ch == 0x7F) {
      sprintf(esc, "\\u%04x", (unsigned int) ch);
      s7step_put(buf, esc, 6);
    } else {
      s7step_putUtf8Char(buf, ch);
    } /* if */
  } /* s7step_putJsonChar */



static void s7step_putJsonCstri (s7stepBufType *buf, const char *text)

  { /* s7step_putJsonCstri */
    s7step_put(buf, "\"", 1);
    if (text != NULL) {
      for (; *text != '\0'; text++) {
        if ((unsigned char) *text >= 0x80) {
          s7step_put(buf, text, 1);   /* already UTF-8 */
        } else {
          s7step_putJsonChar(buf, (charType) (unsigned char) *text);
        } /* if */
      } /* for */
    } /* if */
    s7step_put(buf, "\"", 1);
  } /* s7step_putJsonCstri */



static void s7step_putJsonStri (s7stepBufType *buf, const_striType stri, memSizeType maxLen)

  {
    memSizeType pos;
    memSizeType len;

  /* s7step_putJsonStri */
    s7step_put(buf, "\"", 1);
    if (stri != NULL) {
      len = stri->size < maxLen ? stri->size : maxLen;
      for (pos = 0; pos < len; pos++) {
        s7step_putJsonChar(buf, stri->mem[pos]);
      } /* for */
    } /* if */
    s7step_put(buf, "\"", 1);
  } /* s7step_putJsonStri */



static char *s7step_striToUtf8 (const_striType stri)

  {
    s7stepBufType buf = {NULL, 0, 0};
    memSizeType pos;

  /* s7step_striToUtf8 */
    s7step_put(&buf, "", 0);
    if (stri != NULL) {
      for (pos = 0; pos < stri->size; pos++) {
        s7step_putUtf8Char(&buf, stri->mem[pos]);
      } /* for */
    } /* if */
    return buf.mem;
  } /* s7step_striToUtf8 */



static const char *s7step_objectName (const_objectType obj)

  { /* s7step_objectName */
    if (obj != NULL && HAS_ENTITY(obj) && GET_ENTITY(obj)->ident != NULL) {
      return (const char *) id_string(GET_ENTITY(obj)->ident);
    } else {
      return NULL;
    } /* if */
  } /* s7step_objectName */



static const char *s7step_typeName (const_typeType aType)

  { /* s7step_typeName */
    if (aType != NULL && aType->name != NULL) {
      return (const char *) id_string(aType->name);
    } else {
      return "";
    } /* if */
  } /* s7step_typeName */



/* ---------- values ---------- */

static void s7step_putValue (s7stepBufType *buf, const_objectType obj, int depth);



static void s7step_putTagged (s7stepBufType *buf, const char *tag, const char *text)

  { /* s7step_putTagged */
    s7step_puts(buf, "[\"");
    s7step_puts(buf, tag);
    s7step_puts(buf, "\",");
    s7step_putJsonCstri(buf, text);
    s7step_puts(buf, "]");
  } /* s7step_putTagged */



static void s7step_putInt (s7stepBufType *buf, intType number)

  {
    char digits[INTTYPE_DECIMAL_SIZE + NULL_TERMINATION_LEN];

  /* s7step_putInt */
    sprintf(digits, FMT_D, number);
    if (number <= (intType) 9007199254740991 && number >= -(intType) 9007199254740991) {
      s7step_puts(buf, digits);
    } else {
      s7step_putTagged(buf, "I", digits);
    } /* if */
  } /* s7step_putInt */



static void s7step_putHashTree (s7stepBufType *buf, const_hashElemType elem,
    int depth, memSizeType *shown, boolType *first)

  { /* s7step_putHashTree */
    while (elem != NULL && *shown < S7STEP_MAX_ELEMS) {
      s7step_putHashTree(buf, elem->next_less, depth, shown, first);
      if (*shown >= S7STEP_MAX_ELEMS) {
        return;
      } /* if */
      if (!*first) {
        s7step_puts(buf, ",");
      } /* if */
      *first = FALSE;
      s7step_puts(buf, "[");
      s7step_putValue(buf, &elem->key, depth + 1);
      s7step_puts(buf, ",");
      s7step_putValue(buf, &elem->data, depth + 1);
      s7step_puts(buf, "]");
      (*shown)++;
      elem = elem->next_greater;
    } /* while */
  } /* s7step_putHashTree */



static void s7step_putValue (s7stepBufType *buf, const_objectType obj, int depth)

  {
    char text[64];
    const char *name;
    memSizeType pos;
    memSizeType len;
    unsigned int index;
    boolType first;

  /* s7step_putValue */
    if (obj == NULL) {
      s7step_puts(buf, "null");
      return;
    } /* if */
    if (depth > S7STEP_MAX_DEPTH) {
      s7step_puts(buf, "[\"~\"]");
      return;
    } /* if */
    switch (CATEGORY_OF_OBJ(obj)) {
      case VALUEPARAMOBJECT:
      case REFPARAMOBJECT:
      case RESULTOBJECT:
      case LOCALVOBJECT:
      case VARENUMOBJECT:
      case CONSTENUMOBJECT:
        if (obj->value.objValue == obj) {
          s7step_puts(buf, "null");
        } else {
          s7step_putValue(buf, obj->value.objValue, depth);
        } /* if */
        break;
      case ENUMLITERALOBJECT:
        name = s7step_objectName(obj);
        s7step_putTagged(buf, "e", name != NULL ? name : "?");
        break;
      case INTOBJECT:
        s7step_putInt(buf, obj->value.intValue);
        break;
      case BIGINTOBJECT:
        if (obj->value.bigIntValue != NULL) {
          striType digits = bigStr(obj->value.bigIntValue);
          if (digits != NULL) {
            char *utf8 = s7step_striToUtf8(digits);
            s7step_putTagged(buf, "I", utf8);
            free(utf8);
            FREE_STRI(digits);
          } else {
            s7step_putTagged(buf, "I", "?");
          } /* if */
        } else {
          s7step_puts(buf, "null");
        } /* if */
        break;
      case CHAROBJECT:
        s7step_puts(buf, "[\"c\",\"");
        s7step_putJsonChar(buf, obj->value.charValue);
        s7step_puts(buf, "\"]");
        break;
      case STRIOBJECT:
        s7step_puts(buf, "[\"s\",");
        s7step_putJsonStri(buf, obj->value.striValue, S7STEP_MAX_STR);
        if (obj->value.striValue != NULL && obj->value.striValue->size > S7STEP_MAX_STR) {
          s7step_puts(buf, ",");
          s7step_putUnsigned(buf, (unsigned long) obj->value.striValue->size);
        } /* if */
        s7step_puts(buf, "]");
        break;
#if WITH_FLOAT
      case FLOATOBJECT:
        sprintf(text, "%.15g", (double) obj->value.floatValue);
        s7step_putTagged(buf, "f", text);
        break;
#endif
      case ARRAYOBJECT:
        if (obj->value.arrayValue == NULL) {
          s7step_puts(buf, "null");
        } else {
          const_arrayType arr = obj->value.arrayValue;
          if (arr->max_position >= arr->min_position) {
            len = (memSizeType) (arr->max_position - arr->min_position) + 1;
          } else {
            len = 0;
          } /* if */
          s7step_puts(buf, "[\"a\",");
          s7step_putInt(buf, arr->min_position);
          s7step_puts(buf, ",");
          s7step_putUnsigned(buf, (unsigned long) len);
          s7step_puts(buf, ",[");
          for (pos = 0; pos < len && pos < S7STEP_MAX_ELEMS; pos++) {
            if (pos != 0) {
              s7step_puts(buf, ",");
            } /* if */
            s7step_putValue(buf, &arr->arr[pos], depth + 1);
          } /* for */
          s7step_puts(buf, "]]");
        } /* if */
        break;
      case HASHOBJECT:
        if (obj->value.hashValue == NULL) {
          s7step_puts(buf, "null");
        } else {
          const_hashType hash = obj->value.hashValue;
          memSizeType shown = 0;
          s7step_puts(buf, "[\"h\",");
          s7step_putUnsigned(buf, (unsigned long) hash->size);
          s7step_puts(buf, ",[");
          first = TRUE;
          for (index = 0; index < hash->table_size && shown < S7STEP_MAX_ELEMS; index++) {
            s7step_putHashTree(buf, hash->table[index], depth, &shown, &first);
          } /* for */
          s7step_puts(buf, "]]");
        } /* if */
        break;
      case STRUCTOBJECT:
        if (obj->value.structValue == NULL) {
          s7step_puts(buf, "null");
        } else {
          const_structType stru = obj->value.structValue;
          s7step_puts(buf, "[\"r\",");
          s7step_putJsonCstri(buf, s7step_typeName(obj->type_of));
          s7step_puts(buf, ",[");
          for (pos = 0; pos < stru->size; pos++) {
            if (pos != 0) {
              s7step_puts(buf, ",");
            } /* if */
            name = s7step_objectName(&stru->stru[pos]);
            s7step_puts(buf, "[");
            s7step_putJsonCstri(buf, name != NULL ? name : "?");
            s7step_puts(buf, ",");
            s7step_putValue(buf, &stru->stru[pos], depth + 1);
            s7step_puts(buf, "]");
          } /* for */
          s7step_puts(buf, "]]");
        } /* if */
        break;
      case SETOBJECT:
        if (obj->value.setValue == NULL) {
          s7step_puts(buf, "null");
        } else {
          const_setType set = obj->value.setValue;
          intType position;
          unsigned int bit;
          memSizeType count = 0;
          memSizeType shown = 0;
          s7step_puts(buf, "[\"S\",[");
          for (position = set->min_position; position <= set->max_position; position++) {
            bitSetType elem = set->bitset[position - set->min_position];
            for (bit = 0; elem != 0 && bit < CHAR_BIT * sizeof(bitSetType); bit++) {
              if (elem & ((bitSetType) 1) << bit) {
                if (shown < S7STEP_MAX_ELEMS) {
                  if (shown != 0) {
                    s7step_puts(buf, ",");
                  } /* if */
                  s7step_putInt(buf, position << bitset_shift | (intType) bit);
                  shown++;
                } /* if */
                count++;
              } /* if */
            } /* for */
          } /* for */
          s7step_puts(buf, "],");
          s7step_putUnsigned(buf, (unsigned long) count);
          s7step_puts(buf, "]");
        } /* if */
        break;
      case INTERFACEOBJECT:
      case REFOBJECT:
        if (obj->value.objValue == NULL) {
          s7step_puts(buf, "null");
        } else {
          sprintf(text, "%lx", (unsigned long) (memSizeType) obj->value.objValue);
          s7step_puts(buf, "[\"p\",");
          s7step_putJsonCstri(buf, text);
          s7step_puts(buf, ",");
          s7step_putValue(buf, obj->value.objValue, depth + 1);
          s7step_puts(buf, "]");
        } /* if */
        break;
      default:
        name = s7step_objectName(obj);
        if (name != NULL && name[0] != ' ') {
          s7step_putTagged(buf, "e", name);
        } else {
          s7step_putTagged(buf, "?", (const char *) category_cstri(CATEGORY_OF_OBJ(obj)));
        } /* if */
        break;
    } /* switch */
  } /* s7step_putValue */



/* ---------- output ---------- */

static void s7step_writeLine (void)

  { /* s7step_writeLine */
    if (s7step_out != NULL) {
      s7step_put(&s7step_line, "\n", 1);
      fwrite(s7step_line.mem, 1, s7step_line.len, s7step_out);
    } /* if */
    s7step_line.len = 0;
  } /* s7step_writeLine */



static void s7step_writeWord (unsigned int tag, unsigned long payload)

  {
    unsigned char bytes[4];
    uint32Type word;

  /* s7step_writeWord */
    if (s7step_bin != NULL) {
      word = (uint32Type) ((tag << 29) | (payload & 0x1FFFFFFF));
      bytes[0] = (unsigned char) (word & 0xFF);
      bytes[1] = (unsigned char) ((word >> 8) & 0xFF);
      bytes[2] = (unsigned char) ((word >> 16) & 0xFF);
      bytes[3] = (unsigned char) ((word >> 24) & 0xFF);
      fwrite(bytes, 1, 4, s7step_bin);
    } /* if */
  } /* s7step_writeWord */



static void s7step_emitFile (unsigned int index, const char *path)

  {
    FILE *source;
    int ch;

  /* s7step_emitFile */
    s7step_line.len = 0;
    s7step_puts(&s7step_line, "{\"t\":\"file\",\"id\":");
    s7step_putUnsigned(&s7step_line, (unsigned long) index);
    s7step_puts(&s7step_line, ",\"path\":");
    s7step_putJsonCstri(&s7step_line, path);
    s7step_puts(&s7step_line, ",\"src\":\"");
    source = fopen(path, "rb");
    if (source != NULL) {
      while ((ch = getc(source)) != EOF) {
        if (ch >= 0x80) {
          char byte = (char) ch;
          s7step_put(&s7step_line, &byte, 1);
        } else {
          s7step_putJsonChar(&s7step_line, (charType) ch);
        } /* if */
      } /* while */
      fclose(source);
    } /* if */
    s7step_puts(&s7step_line, "\"}");
    s7step_writeLine();
  } /* s7step_emitFile */



/* Index of a traced file (1, 2, ...) or 0 if fileNum is not traced. */
static unsigned int s7step_tracedFile (fileNumType fileNum)

  {
    inFileType inFile;
    char *path;
    boolType traced = FALSE;

  /* s7step_tracedFile */
    if (fileNum == 0 || fileNum >= S7STEP_MAX_FILES) {
      return 0;
    } else if (s7step_fileIndex[fileNum] != 0) {
      return s7step_fileIndex[fileNum] > 0 ? (unsigned int) s7step_fileIndex[fileNum] : 0;
    } /* if */
    s7step_fileIndex[fileNum] = -1;
    inFile = prog != NULL ? prog->fileList : NULL;
    while (inFile != NULL && inFile->file_number != fileNum) {
      inFile = inFile->next;
    } /* while */
    if (inFile != NULL && s7step_numTracedFiles < S7STEP_MAX_TRACED_FILES) {
      path = s7step_striToUtf8(inFile->path != NULL ? inFile->path : inFile->name);
      if (path != NULL) {
        if (prog->program_path != NULL && inFile->path != NULL &&
            inFile->path->size == prog->program_path->size &&
            memcmp(inFile->path->mem, prog->program_path->mem,
                   inFile->path->size * sizeof(strElemType)) == 0) {
          traced = TRUE;
        } else if (s7step_prefix != NULL &&
                   strncmp(path, s7step_prefix, strlen(s7step_prefix)) == 0) {
          traced = TRUE;
        } /* if */
        if (traced) {
          s7step_numTracedFiles++;
          s7step_fileIndex[fileNum] = (short) s7step_numTracedFiles;
          s7step_emitFile(s7step_numTracedFiles, path);
        } /* if */
        free(path);
      } /* if */
    } /* if */
    return s7step_fileIndex[fileNum] > 0 ? (unsigned int) s7step_fileIndex[fileNum] : 0;
  } /* s7step_tracedFile */



/* ---------- frames ---------- */

static objectType s7step_currentValue (unsigned int frameIdx, unsigned int varIdx)

  {
    s7stepFrameType *frame = &s7step_frames[frameIdx];
    s7stepFrameType *newer = NULL;
    unsigned int idx;
    listType elem;

  /* s7step_currentValue */
    /* An older activation of a recursive function keeps its values in */
    /* the backup lists of the next newer activation of the same block. */
    for (idx = frameIdx + 1; idx < s7step_depth && newer == NULL; idx++) {
      if (s7step_frames[idx].block == frame->block) {
        newer = &s7step_frames[idx];
      } /* if */
    } /* for */
    if (newer == NULL) {
      return frame->formals[varIdx]->value.objValue;
    } else if (frame->kind[varIdx] == S7STEP_RESULT) {
      return newer->backupResult;
    } /* if */
    elem = frame->kind[varIdx] == S7STEP_PARAM ? newer->backupParams : newer->backupLocals;
    for (idx = 0; idx < frame->pos[varIdx] && elem != NULL; idx++) {
      elem = elem->next;
    } /* for */
    return elem != NULL ? elem->obj : NULL;
  } /* s7step_currentValue */



/* ---------- change detection ---------- */

#define S7STEP_MIX(H,X) ((H) = ((H) ^ (s7stepHashType) (X)) * (s7stepHashType) 0x100000001b3ULL, \
                         (H) ^= (H) >> 29)

/* Follow variables and parameters to the object that holds the value. */
static const_objectType s7step_deref (const_objectType obj)

  {
    int hops = 0;

  /* s7step_deref */
    while (obj != NULL && hops < 8 &&
           (CATEGORY_OF_OBJ(obj) == VALUEPARAMOBJECT || CATEGORY_OF_OBJ(obj) == REFPARAMOBJECT ||
            CATEGORY_OF_OBJ(obj) == RESULTOBJECT || CATEGORY_OF_OBJ(obj) == LOCALVOBJECT ||
            CATEGORY_OF_OBJ(obj) == VARENUMOBJECT || CATEGORY_OF_OBJ(obj) == CONSTENUMOBJECT)) {
      if (obj->value.objValue == obj) {
        return NULL;
      } /* if */
      obj = obj->value.objValue;
      hops++;
    } /* while */
    return obj;
  } /* s7step_deref */



static s7stepHashType s7step_hashValue (const_objectType obj, int depth);



static void s7step_hashTree (s7stepHashType *hash, const_hashElemType elem,
    int depth, memSizeType *shown)

  { /* s7step_hashTree */
    while (elem != NULL && *shown < S7STEP_MAX_ELEMS) {
      s7step_hashTree(hash, elem->next_less, depth, shown);
      if (*shown >= S7STEP_MAX_ELEMS) {
        return;
      } /* if */
      S7STEP_MIX(*hash, s7step_hashValue(&elem->key, depth + 1));
      S7STEP_MIX(*hash, s7step_hashValue(&elem->data, depth + 1));
      (*shown)++;
      elem = elem->next_greater;
    } /* while */
  } /* s7step_hashTree */



/* A hash of everything s7step_putValue would write for obj. */
static s7stepHashType s7step_hashValue (const_objectType obj, int depth)

  {
    s7stepHashType hash = (s7stepHashType) 0xcbf29ce484222325ULL;
    memSizeType pos;
    memSizeType len;
    unsigned int index;

  /* s7step_hashValue */
    obj = s7step_deref(obj);
    if (obj == NULL) {
      return 1;
    } else if (depth > S7STEP_MAX_DEPTH) {
      return 2;
    } /* if */
    S7STEP_MIX(hash, CATEGORY_OF_OBJ(obj));
    switch (CATEGORY_OF_OBJ(obj)) {
      case INTOBJECT:
        S7STEP_MIX(hash, obj->value.intValue);
        break;
      case CHAROBJECT:
        S7STEP_MIX(hash, obj->value.charValue);
        break;
#if WITH_FLOAT
      case FLOATOBJECT: {
          double number = (double) obj->value.floatValue;
          uint64Type bits;
          memcpy(&bits, &number, sizeof(bits));
          S7STEP_MIX(hash, bits);
        }
        break;
#endif
      case STRIOBJECT:
        if (obj->value.striValue != NULL) {
          len = obj->value.striValue->size;
          S7STEP_MIX(hash, len);
          for (pos = 0; pos < len && pos < S7STEP_MAX_STR; pos++) {
            S7STEP_MIX(hash, obj->value.striValue->mem[pos]);
          } /* for */
        } /* if */
        break;
      case ARRAYOBJECT:
        if (obj->value.arrayValue != NULL) {
          const_arrayType arr = obj->value.arrayValue;
          len = arr->max_position >= arr->min_position ?
                (memSizeType) (arr->max_position - arr->min_position) + 1 : 0;
          S7STEP_MIX(hash, arr->min_position);
          S7STEP_MIX(hash, len);
          for (pos = 0; pos < len && pos < S7STEP_MAX_ELEMS; pos++) {
            S7STEP_MIX(hash, s7step_hashValue(&arr->arr[pos], depth + 1));
          } /* for */
        } /* if */
        break;
      case HASHOBJECT:
        if (obj->value.hashValue != NULL) {
          memSizeType shown = 0;
          S7STEP_MIX(hash, obj->value.hashValue->size);
          for (index = 0; index < obj->value.hashValue->table_size; index++) {
            s7step_hashTree(&hash, obj->value.hashValue->table[index], depth, &shown);
          } /* for */
        } /* if */
        break;
      case STRUCTOBJECT:
        if (obj->value.structValue != NULL) {
          for (pos = 0; pos < obj->value.structValue->size; pos++) {
            S7STEP_MIX(hash, s7step_hashValue(&obj->value.structValue->stru[pos], depth + 1));
          } /* for */
        } /* if */
        break;
      case INTERFACEOBJECT:
      case REFOBJECT:
        S7STEP_MIX(hash, (memSizeType) obj->value.objValue);
        if (obj->value.objValue != NULL) {
          S7STEP_MIX(hash, s7step_hashValue(obj->value.objValue, depth + 1));
        } /* if */
        break;
      default: {
          /* rare: sets, big integers, enums, ...: hash what would be written */
          s7stepBufType text = {NULL, 0, 0};
          s7step_putValue(&text, obj, depth);
          for (pos = 0; pos < text.len; pos++) {
            S7STEP_MIX(hash, (unsigned char) text.mem[pos]);
          } /* for */
          free(text.mem);
        }
        break;
    } /* switch */
    return hash;
  } /* s7step_hashValue */



static void s7step_collectTree (const_hashElemType elem, memSizeType *shown)

  { /* s7step_collectTree */
    while (elem != NULL && *shown < S7STEP_MAX_ELEMS) {
      s7step_collectTree(elem->next_less, shown);
      if (*shown >= S7STEP_MAX_ELEMS) {
        return;
      } /* if */
      s7step_elemPtr[(*shown)++] = elem;
      elem = elem->next_greater;
    } /* while */
  } /* s7step_collectTree */



/* Write [frame,var,value] if the variable changed since it was last written. */
/* For an array or hash with the same size only the changed elements are     */
/* written, as ["d",[[position,element],...]] (a hash element is [key,data]). */
static boolType s7step_putChange (unsigned int frameIdx, unsigned int varIdx, boolType first)

  {
    s7stepVarStateType *state = &s7step_frames[frameIdx].state[varIdx];
    const_objectType value;
    s7stepHashType hash = (s7stepHashType) 0xcbf29ce484222325ULL;
    char tag = 0;
    intType minIdx = 0;
    memSizeType length = 0;
    memSizeType numElems = 0;
    memSizeType pos;
    memSizeType changed = 0;
    memSizeType common;
    unsigned int index;

  /* s7step_putChange */
    if (s7step_elemHash == NULL) {
      s7step_elemHash = (s7stepHashType *) malloc(S7STEP_MAX_ELEMS * sizeof(s7stepHashType));
      s7step_elemPtr = (const_hashElemType *) malloc(S7STEP_MAX_ELEMS * sizeof(const_hashElemType));
      if (s7step_elemHash == NULL || s7step_elemPtr == NULL) {
        s7step_active = FALSE;
        return first;
      } /* if */
    } /* if */
    value = s7step_deref(s7step_currentValue(frameIdx, varIdx));
    if (value != NULL && CATEGORY_OF_OBJ(value) == ARRAYOBJECT && value->value.arrayValue != NULL) {
      const_arrayType arr = value->value.arrayValue;
      tag = 'a';
      minIdx = arr->min_position;
      length = arr->max_position >= arr->min_position ?
               (memSizeType) (arr->max_position - arr->min_position) + 1 : 0;
      numElems = length < S7STEP_MAX_ELEMS ? length : S7STEP_MAX_ELEMS;
      for (pos = 0; pos < numElems; pos++) {
        s7step_elemHash[pos] = s7step_hashValue(&arr->arr[pos], 1);
      } /* for */
    } else if (value != NULL && CATEGORY_OF_OBJ(value) == HASHOBJECT && value->value.hashValue != NULL) {
      tag = 'h';
      length = value->value.hashValue->size;
      for (index = 0; index < value->value.hashValue->table_size; index++) {
        s7step_collectTree(value->value.hashValue->table[index], &numElems);
      } /* for */
      for (pos = 0; pos < numElems; pos++) {
        s7stepHashType elemHash = s7step_hashValue(&s7step_elemPtr[pos]->key, 1);
        S7STEP_MIX(elemHash, s7step_hashValue(&s7step_elemPtr[pos]->data, 1));
        s7step_elemHash[pos] = elemHash;
      } /* for */
    } /* if */
    if (tag != 0) {
      S7STEP_MIX(hash, tag);
      S7STEP_MIX(hash, minIdx);
      S7STEP_MIX(hash, length);
      for (pos = 0; pos < numElems; pos++) {
        S7STEP_MIX(hash, s7step_elemHash[pos]);
      } /* for */
    } else {
      hash = s7step_hashValue(value, 0);
    } /* if */
    if (state->written && state->hash == hash) {
      return first;
    } /* if */
    if (!first) {
      s7step_puts(&s7step_line, ",");
    } /* if */
    s7step_puts(&s7step_line, "[");
    s7step_putUnsigned(&s7step_line, frameIdx);
    s7step_puts(&s7step_line, ",");
    s7step_putUnsigned(&s7step_line, varIdx);
    s7step_puts(&s7step_line, ",");
    common = state->numElems < numElems ? state->numElems : numElems;
    if (tag != 0 && state->written && state->tag == tag && state->minIdx == minIdx) {
      changed = numElems - common;
      for (pos = 0; pos < common; pos++) {
        if (state->elemHash[pos] != s7step_elemHash[pos]) {
          changed++;
        } /* if */
      } /* for */
    } else {
      changed = numElems + 1;   /* write the whole value */
    } /* if */
    if (changed * 2 <= numElems) {
      boolType firstElem = TRUE;
      s7step_puts(&s7step_line, "[\"d\",");
      s7step_putUnsigned(&s7step_line, (unsigned long) length);
      s7step_puts(&s7step_line, ",[");
      for (pos = 0; pos < numElems; pos++) {
        if (pos >= common || state->elemHash[pos] != s7step_elemHash[pos]) {
          if (!firstElem) {
            s7step_puts(&s7step_line, ",");
          } /* if */
          firstElem = FALSE;
          s7step_puts(&s7step_line, "[");
          s7step_putUnsigned(&s7step_line, (unsigned long) pos);
          s7step_puts(&s7step_line, ",");
          if (tag == 'a') {
            s7step_putValue(&s7step_line, &value->value.arrayValue->arr[pos], 1);
          } else {
            s7step_puts(&s7step_line, "[");
            s7step_putValue(&s7step_line, &s7step_elemPtr[pos]->key, 1);
            s7step_puts(&s7step_line, ",");
            s7step_putValue(&s7step_line, &s7step_elemPtr[pos]->data, 1);
            s7step_puts(&s7step_line, "]");
          } /* if */
          s7step_puts(&s7step_line, "]");
        } /* if */
      } /* for */
      s7step_puts(&s7step_line, "]]");
    } else {
      s7step_putValue(&s7step_line, value, 0);
    } /* if */
    s7step_puts(&s7step_line, "]");
    /* remember what was written */
    state->written = TRUE;
    state->hash = hash;
    state->tag = tag;
    state->minIdx = minIdx;
    state->length = length;
    if (tag != 0) {
      if (state->elemHash == NULL || state->numElems < numElems) {
        s7stepHashType *resized = (s7stepHashType *)
            realloc(state->elemHash, (numElems + 1) * sizeof(s7stepHashType));
        if (resized == NULL) {
          state->written = FALSE;
          return FALSE;
        } /* if */
        state->elemHash = resized;
      } /* if */
      memcpy(state->elemHash, s7step_elemHash, numElems * sizeof(s7stepHashType));
    } /* if */
    state->numElems = numElems;
    return FALSE;
  } /* s7step_putChange */



/* Append the changed variables of the shown frames as "c":[...]. */
static void s7step_putChanges (void)

  {
    unsigned int frameIdx;
    unsigned int varIdx;
    boolType first = TRUE;

  /* s7step_putChanges */
    s7step_puts(&s7step_line, ",\"c\":[");
    frameIdx = s7step_depth > S7STEP_SHOWN_FRAMES ? s7step_depth - S7STEP_SHOWN_FRAMES : 0;
    for (; frameIdx < s7step_depth && s7step_active; frameIdx++) {
      for (varIdx = 0; varIdx < s7step_frames[frameIdx].numVars; varIdx++) {
        first = s7step_putChange(frameIdx, varIdx, first);
      } /* for */
    } /* for */
    s7step_puts(&s7step_line, "]");
  } /* s7step_putChanges */



/* ---------- steps ---------- */

static void s7step_finish (void)

  { /* s7step_finish */
    if (s7step_finished) {
      return;
    } /* if */
    s7step_finished = TRUE;
    s7step_active = FALSE;
    if (s7step_out != NULL) {
      s7step_line.len = 0;
      s7step_puts(&s7step_line, "{\"t\":\"end\",\"steps\":");
      s7step_putUnsigned(&s7step_line, s7step_steps);
      s7step_puts(&s7step_line, s7step_limitHit ? ",\"limit\":true" : ",\"limit\":false");
      s7step_puts(&s7step_line, ",\"from\":");
      s7step_putUnsigned(&s7step_line, s7step_winFrom);
      s7step_puts(&s7step_line, ",\"to\":");
      s7step_putUnsigned(&s7step_line, s7step_winTo);
      s7step_puts(&s7step_line, "}");
      s7step_writeLine();
      fclose(s7step_out);
      s7step_out = NULL;
    } /* if */
    if (s7step_bin != NULL) {
      fclose(s7step_bin);
      s7step_bin = NULL;
    } /* if */
#ifdef __EMSCRIPTEN__
    EM_ASM({ if (typeof Module.s7stepDone === "function") Module.s7stepDone(); });
#endif
  } /* s7step_finish */



static boolType s7step_inWindow (void)

  { /* s7step_inWindow */
    return s7step_steps >= s7step_winFrom && s7step_steps < s7step_winTo;
  } /* s7step_inWindow */



/* Write the step word and, inside the window, start the "s" event. */
/* Returns TRUE if the "s" event was started (s7step_endStep ends it). */
static boolType s7step_beginStep (unsigned int tag, unsigned int file, unsigned int line)

  {
    unsigned int frameIdx;
    unsigned int varIdx;

  /* s7step_beginStep */
    s7step_writeWord(tag, ((unsigned long) file << 20) |
                          (line > S7STEP_MAX_LINE ? S7STEP_MAX_LINE : line));
    if (!s7step_inWindow()) {
      return FALSE;
    } /* if */
    if (s7step_steps == s7step_winFrom) {
      /* first step of the window: write every variable */
      for (frameIdx = 0; frameIdx < s7step_depth; frameIdx++) {
        for (varIdx = 0; varIdx < s7step_frames[frameIdx].numVars; varIdx++) {
          s7step_frames[frameIdx].state[varIdx].written = FALSE;
        } /* for */
      } /* for */
    } /* if */
    s7step_line.len = 0;
    s7step_puts(&s7step_line, "{\"t\":\"s\",\"n\":");
    s7step_putUnsigned(&s7step_line, s7step_steps);
    s7step_putChanges();
    return TRUE;
  } /* s7step_beginStep */



static void s7step_endStep (boolType started)

  { /* s7step_endStep */
    if (started) {
      s7step_puts(&s7step_line, "}");
      s7step_writeLine();
    } /* if */
    s7step_steps++;
    if (s7step_steps >= s7step_maxSteps) {
      s7step_limitHit = TRUE;
      s7step_finish();
    } else if (s7step_stopAfterWindow && s7step_steps >= s7step_winTo) {
      s7step_finish();
    } /* if */
  } /* s7step_endStep */



/* ---------- hooks ---------- */

/* Called by exec_call for every call object. */
static void s7step_onCall (const_objectType object)

  {
    s7stepFrameType *frame;
    unsigned int file;
    lineNumType line;

  /* s7step_onCall */
    if (s7step_depth == 0 || !HAS_POSINFO(object)) {
      return;
    } /* if */
    if (CATEGORY_OF_OBJ(object->value.listValue->obj) == ACTOBJECT &&
        object->value.listValue->obj->value.actValue == prc_semicolon) {
      /* "a; b" is a call of ";" positioned at the semicolon, after "a". */
      return;
    } /* if */
    file = s7step_tracedFile(POSINFO_FILE_NUM(object));
    if (file == 0) {
      return;
    } /* if */
    line = POSINFO_LINE_NUM(object);
    frame = &s7step_frames[s7step_depth - 1];
    if (line != frame->lastLine || file != frame->lastFile || object == frame->anchor) {
      frame->anchor = (objectType) object;
      frame->lastLine = line;
      frame->lastFile = file;
      s7step_exceptionShown = FALSE;
      s7step_endStep(s7step_beginStep(S7STEP_TAG_STEP, file, line));
    } /* if */
  } /* s7step_onCall */



static void s7step_putVarDecl (const_objectType formal, const char *kind)

  {
    const char *name;

  /* s7step_putVarDecl */
    name = s7step_objectName(formal);
    s7step_puts(&s7step_line, "[");
    s7step_putJsonCstri(&s7step_line, name != NULL ? name : "?");
    s7step_puts(&s7step_line, ",\"");
    s7step_puts(&s7step_line, kind);
    s7step_puts(&s7step_line, "\",");
    s7step_putJsonCstri(&s7step_line, s7step_typeName(formal->type_of));
    s7step_puts(&s7step_line, "]");
  } /* s7step_putVarDecl */



/* Id of the function of block; a "fn" event is written when it is new. */
static unsigned int s7step_funcId (s7stepFrameType *frame, const char *name)

  {
    unsigned int mask;
    unsigned int index;
    unsigned int varIdx;
    s7stepFuncType *oldFuncs;
    unsigned int oldSize;

  /* s7step_funcId */
    if (s7step_numFuncs * 2 >= s7step_funcsSize) {
      oldFuncs = s7step_funcs;
      oldSize = s7step_funcsSize;
      s7step_funcsSize = oldSize == 0 ? 256 : oldSize * 2;
      s7step_funcs = (s7stepFuncType *) calloc(s7step_funcsSize, sizeof(s7stepFuncType));
      if (s7step_funcs == NULL) {
        s7step_funcs = oldFuncs;
        s7step_funcsSize = oldSize;
        s7step_active = FALSE;
        return 0;
      } /* if */
      mask = s7step_funcsSize - 1;
      for (index = 0; index < oldSize; index++) {
        if (oldFuncs[index].block != NULL) {
          unsigned int slot = (unsigned int) (((memSizeType) oldFuncs[index].block >> 4) & mask);
          while (s7step_funcs[slot].block != NULL) {
            slot = (slot + 1) & mask;
          } /* while */
          s7step_funcs[slot] = oldFuncs[index];
        } /* if */
      } /* for */
      free(oldFuncs);
    } /* if */
    mask = s7step_funcsSize - 1;
    index = (unsigned int) (((memSizeType) frame->block >> 4) & mask);
    while (s7step_funcs[index].block != NULL) {
      if (s7step_funcs[index].block == frame->block) {
        return s7step_funcs[index].id;
      } /* if */
      index = (index + 1) & mask;
    } /* while */
    s7step_funcs[index].block = frame->block;
    s7step_funcs[index].id = s7step_numFuncs;
    s7step_numFuncs++;
    s7step_line.len = 0;
    s7step_puts(&s7step_line, "{\"t\":\"fn\",\"id\":");
    s7step_putUnsigned(&s7step_line, s7step_funcs[index].id);
    s7step_puts(&s7step_line, ",\"name\":");
    s7step_putJsonCstri(&s7step_line, name != NULL ? name : "(function)");
    s7step_puts(&s7step_line, ",\"f\":");
    s7step_putUnsigned(&s7step_line, frame->declFile);
    s7step_puts(&s7step_line, ",\"l\":");
    s7step_putUnsigned(&s7step_line, frame->declLine);
    s7step_puts(&s7step_line, ",\"vars\":[");
    for (varIdx = 0; varIdx < frame->numVars; varIdx++) {
      if (varIdx != 0) {
        s7step_puts(&s7step_line, ",");
      } /* if */
      s7step_putVarDecl(frame->formals[varIdx],
          frame->kind[varIdx] == S7STEP_RESULT ? "result" :
          frame->kind[varIdx] == S7STEP_LOCAL ? "local" :
          CATEGORY_OF_OBJ(frame->formals[varIdx]) == REFPARAMOBJECT &&
          VAR_OBJECT(frame->formals[varIdx]) ? "inout" : "in");
    } /* for */
    s7step_puts(&s7step_line, "]}");
    s7step_writeLine();
    return s7step_funcs[index].id;
  } /* s7step_funcId */



static void s7step_freeFrame (s7stepFrameType *frame)

  {
    unsigned int idx;

  /* s7step_freeFrame */
    if (frame->state != NULL) {
      for (idx = 0; idx < frame->numVars; idx++) {
        free(frame->state[idx].elemHash);
      } /* for */
    } /* if */
    free(frame->formals);
    free(frame->state);
    free(frame->kind);
    free(frame->pos);
  } /* s7step_freeFrame */



/* Called by exec_lambda when the body of a function is about to run. */
/* Returns TRUE if a frame was pushed (s7step_onLeave must follow).   */
static boolType s7step_onEnter (const_blockType block, objectType object,
    listType backupParams, listType backupLocals, objectType backupResult)

  {
    const_objectType funcObj;
    const char *name;
    s7stepFrameType *frame;
    locListType loc;
    unsigned int file;
    unsigned int numVars = 0;
    unsigned int idx;
    unsigned int pos;

  /* s7step_onEnter */
    if (block->body == NULL || !HAS_POSINFO(block->body)) {
      return FALSE;
    } /* if */
    file = s7step_tracedFile(POSINFO_FILE_NUM(block->body));
    if (file == 0) {
      return FALSE;
    } /* if */
    if (object != NULL && (CATEGORY_OF_OBJ(object) == CALLOBJECT ||
                           CATEGORY_OF_OBJ(object) == MATCHOBJECT)) {
      funcObj = object->value.listValue->obj;
    } else {
      funcObj = object;
    } /* if */
    name = s7step_objectName(funcObj);
    if (name == NULL || name[0] == ' ') {
      /* A function like fact(n) has the symbol "fact" in its parameter list. */
      name = NULL;
      for (loc = block->params; loc != NULL && name == NULL; loc = loc->next) {
        if (CATEGORY_OF_OBJ(loc->local.object) == SYMBOLOBJECT) {
          name = s7step_objectName(loc->local.object);
        } /* if */
      } /* for */
    } /* if */
    if (s7step_depth == s7step_capacity) {
      unsigned int newCapacity = s7step_capacity == 0 ? 64 : s7step_capacity * 2;
      s7stepFrameType *newFrames = (s7stepFrameType *)
          realloc(s7step_frames, newCapacity * sizeof(s7stepFrameType));
      if (newFrames == NULL) {
        s7step_active = FALSE;
        return FALSE;
      } /* if */
      s7step_frames = newFrames;
      s7step_capacity = newCapacity;
    } /* if */
    for (loc = block->params; loc != NULL; loc = loc->next) {
      if (S7STEP_IS_PARAM(loc->local.object)) {
        numVars++;
      } /* if */
    } /* for */
    if (block->result.object != NULL) {
      numVars++;
    } /* if */
    for (loc = block->local_vars; loc != NULL; loc = loc->next) {
      numVars++;
    } /* for */
    frame = &s7step_frames[s7step_depth];
    memset(frame, 0, sizeof(s7stepFrameType));
    frame->block = block;
    frame->backupParams = backupParams;
    frame->backupLocals = backupLocals;
    frame->backupResult = backupResult;
    frame->numVars = numVars;
    frame->formals = (objectType *) calloc(numVars + 1, sizeof(objectType));
    frame->state = (s7stepVarStateType *) calloc(numVars + 1, sizeof(s7stepVarStateType));
    frame->kind = (unsigned char *) calloc(numVars + 1, sizeof(unsigned char));
    frame->pos = (unsigned int *) calloc(numVars + 1, sizeof(unsigned int));
    if (frame->formals == NULL || frame->state == NULL ||
        frame->kind == NULL || frame->pos == NULL) {
      s7step_freeFrame(frame);
      s7step_active = FALSE;
      return FALSE;
    } /* if */
    frame->declFile = file;
    frame->declLine = funcObj != NULL && HAS_PROPERTY(funcObj) && PROPERTY_LINE_NUM(funcObj) != 0 ?
                      PROPERTY_LINE_NUM(funcObj) : POSINFO_LINE_NUM(block->body);
    idx = 0;
    pos = 0;
    for (loc = block->params; loc != NULL; loc = loc->next, pos++) {
      if (S7STEP_IS_PARAM(loc->local.object)) {
        frame->formals[idx] = loc->local.object;
        frame->kind[idx] = S7STEP_PARAM;
        frame->pos[idx++] = pos;
      } /* if */
    } /* for */
    if (block->result.object != NULL) {
      frame->formals[idx] = block->result.object;
      frame->kind[idx++] = S7STEP_RESULT;
    } /* if */
    pos = 0;
    for (loc = block->local_vars; loc != NULL; loc = loc->next, pos++) {
      frame->formals[idx] = loc->local.object;
      frame->kind[idx] = S7STEP_LOCAL;
      frame->pos[idx++] = pos;
    } /* for */
    frame->funcId = s7step_funcId(frame, name);
    s7step_writeWord(S7STEP_TAG_CALL, frame->funcId);
    s7step_depth++;
    return TRUE;
  } /* s7step_onEnter */



/* Called by exec_lambda after the body of a traced function ran. */
static void s7step_onLeave (objectType bodyResult, const_blockType block)

  {
    s7stepFrameType *frame;
    unsigned int file;
    unsigned int line;
    boolType started;

  /* s7step_onLeave */
    if (s7step_depth == 0) {
      return;
    } /* if */
    frame = &s7step_frames[s7step_depth - 1];
    if (s7step_active) {
      file = frame->lastFile != 0 ? frame->lastFile : frame->declFile;
      line = frame->lastFile != 0 ? frame->lastLine : frame->declLine;
      if (fail_flag) {
        if (!s7step_exceptionShown) {
          const char *excName = s7step_objectName(fail_value);
          s7step_exceptionShown = TRUE;
          s7step_line.len = 0;
          s7step_puts(&s7step_line, "{\"t\":\"x\",\"n\":");
          s7step_putUnsigned(&s7step_line, s7step_steps);
          s7step_puts(&s7step_line, ",\"x\":");
          s7step_putJsonCstri(&s7step_line, excName != NULL ? excName : "exception");
          s7step_puts(&s7step_line, "}");
          s7step_writeLine();
          s7step_endStep(s7step_beginStep(S7STEP_TAG_EXC, file, line));
        } /* if */
      } else {
        started = s7step_beginStep(S7STEP_TAG_RET, file, line);
        if (started) {
          s7step_puts(&s7step_line, ",\"rv\":");
          s7step_val.len = 0;
          if (block->result.object != NULL) {
            s7step_putValue(&s7step_val, block->result.object->value.objValue, 0);
            s7step_put(&s7step_line, s7step_val.mem, s7step_val.len);
          } else if (bodyResult != NULL && CATEGORY_OF_OBJ(bodyResult) != ENUMLITERALOBJECT &&
                     bodyResult->type_of != NULL && bodyResult->type_of->name != NULL &&
                     strcmp((const char *) id_string(bodyResult->type_of->name), "void") != 0) {
            s7step_putValue(&s7step_val, bodyResult, 0);
            s7step_put(&s7step_line, s7step_val.mem, s7step_val.len);
          } else {
            s7step_puts(&s7step_line, "null");
          } /* if */
        } /* if */
        s7step_endStep(started);
      } /* if */
    } /* if */
    if (s7step_active) {
      s7step_writeWord(S7STEP_TAG_POP, 0);
    } /* if */
    s7step_freeFrame(frame);
    s7step_depth--;
    if (s7step_depth == 0) {
      s7step_finish();
    } /* if */
  } /* s7step_onLeave */



static void s7step_atExit (void)

  { /* s7step_atExit */
    s7step_finish();
  } /* s7step_atExit */



/* Called by s7.c for the options -y, -Y and -W. */
void s7step_setOption (char option, const_striType value)

  {
    char *spec;
    char *rest;
    char *binName;

  /* s7step_setOption */
    spec = s7step_striToUtf8(value);
    if (spec == NULL) {
      return;
    } /* if */
    if (option == 'y') {
      /* "-y 5000:trace.jsonl" limits the number of recorded steps */
      rest = spec;
      if (strspn(spec, "0123456789") > 0 && spec[strspn(spec, "0123456789")] == ':') {
        s7step_maxSteps = strtoul(spec, &rest, 10);
        rest++;
      } /* if */
      binName = (char *) malloc(strlen(rest) + 5);
      if (binName != NULL) {
        strcpy(binName, rest);
        strcat(binName, ".bin");
        s7step_out = fopen(rest, "w");
        s7step_bin = fopen(binName, "wb");
        free(binName);
      } /* if */
      if (s7step_out != NULL && s7step_bin != NULL) {
        setvbuf(s7step_out, NULL, _IOFBF, 1 << 16);
        setvbuf(s7step_bin, NULL, _IOFBF, 1 << 16);
        s7step_active = s7step_maxSteps > 0;
        atexit(s7step_atExit);
      } else {
        printf("*** Cannot open the step trace files %s and %s.bin\n", rest, rest);
      } /* if */
      free(spec);
    } else if (option == 'Y') {
      free(s7step_prefix);
      s7step_prefix = spec;
    } else if (option == 'W') {
      /* "-W from:count" or "-W from:count:stop" */
      s7step_winFrom = strtoul(spec, &rest, 10);
      s7step_winTo = s7step_winFrom + S7STEP_DEFAULT_WINDOW;
      if (*rest == ':') {
        s7step_winTo = s7step_winFrom + strtoul(rest + 1, &rest, 10);
      } /* if */
      s7step_stopAfterWindow = strcmp(rest, ":stop") == 0;
      free(spec);
    } else {
      free(spec);
    } /* if */
  } /* s7step_setOption */



#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE unsigned long s7step_count (void)

  { /* s7step_count */
    return s7step_steps;
  } /* s7step_count */
#endif
