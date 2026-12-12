#!/usr/bin/env python3
"""Add the step tracer (s7step.c) to a Seed7 source tree; used by ci/build-seed7.sh.

  python3 ci/seed7-stepper/apply.py <seed7>/src

Copies s7step.c next to exec.c, includes it at the end of exec.c, hooks it into
exec_call and exec_lambda, and adds the options -y, -Y and -W (see s7step.c) to s7.
Each edit replaces one exact piece of upstream code; if Seed7 changes that code, this
script stops with an error instead of producing an interpreter without the hooks.
The hooks cost one test of a global flag per call when tracing is off, and only the
interpreter uses them (compiled programs do not contain exec.c).
"""

import shutil
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
MARK = "/* s7step */"


def edit(path: Path, replacements: list[tuple[str, str]]) -> None:
    text = path.read_text(encoding="latin-1")
    if MARK in text:
        print(f"{path.name}: already patched")
        return
    for old, new in replacements:
        if text.count(old) != 1:
            sys.exit(f"error: {path.name}: expected exactly one occurrence of:\n{old}")
        text = text.replace(old, new)
    path.write_text(text, encoding="latin-1")
    print(f"{path.name}: patched")


def main() -> None:
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    src = Path(sys.argv[1])
    shutil.copy2(HERE / "s7step.c", src / "s7step.c")

    edit(src / "exec.c", [
        ('#include "exec.h"\n',
         '#include "exec.h"\n'
         '#include "big_drv.h"  ' + MARK + '\n'
         '#include "set_rtl.h"  ' + MARK + '\n\n'
         'static boolType s7step_active;  ' + MARK + '\n'
         'static void s7step_onCall (const_objectType object);\n'
         'static boolType s7step_onEnter (const_blockType block, objectType object,\n'
         '    listType backupParams, listType backupLocals, objectType backupResult);\n'
         'static void s7step_onLeave (objectType bodyResult, const_blockType block);\n'),
        ('        if (res_init(&block->result, &backup_block_result)) {\n'
         '          result = exec_call(block->body);\n',
         '        if (res_init(&block->result, &backup_block_result)) {\n'
         '          boolType s7stepPushed = s7step_active &&  ' + MARK + '\n'
         '              s7step_onEnter(block, object, backup_form_params, backup_loc_var,\n'
         '                             block->result.object != NULL ? backup_block_result : NULL);\n'
         '          result = exec_call(block->body);\n'
         '          if (s7stepPushed) {\n'
         '            s7step_onLeave(result, block);\n'
         '          } /* if */\n'),
        ('    subroutine_object = object->value.listValue->obj;\n'
         '    actual_parameters = object->value.listValue->next;\n',
         '    if (unlikely(s7step_active)) {  ' + MARK + '\n'
         '      s7step_onCall(object);\n'
         '    } /* if */\n'
         '    subroutine_object = object->value.listValue->obj;\n'
         '    actual_parameters = object->value.listValue->next;\n'),
        ('  } /* exec_expr */\n',
         '  } /* exec_expr */\n\n\n\n#include "s7step.c"  ' + MARK + '\n'),
    ])

    edit(src / "s7.c", [
        ('static void processOptions (rtlArrayType arg_v, const optionType option)\n',
         'void s7step_setOption (char option, const_striType value);  ' + MARK + '\n\n\n\n'
         'static void processOptions (rtlArrayType arg_v, const optionType option)\n'),
        ('            case \'q\':\n'
         '              verbosity_level = 0;\n'
         '              break;\n',
         '            case \'q\':\n'
         '              verbosity_level = 0;\n'
         '              break;\n'
         '            case \'y\':  ' + MARK + '\n'
         '            case \'Y\':\n'
         '            case \'W\':\n'
         '              if (position < arg_v->max_position - 1) {\n'
         '                char s7stepOption = (char) opt->mem[1];\n'
         '                arg_v->arr[position].value.striValue = NULL;\n'
         '                FREE_STRI(opt);\n'
         '                position++;\n'
         '                opt = arg_v->arr[position].value.striValue;\n'
         '                s7step_setOption(s7stepOption, opt);\n'
         '              } /* if */\n'
         '              break;\n'),
    ])


if __name__ == "__main__":
    main()
