#!/usr/bin/env python3
"""Самопроверка сторожа флага «не используется» (check_unused_params.py).

Проверка идёт на временном дереве, а не на репозитории: оба сторожа
копируются в <tmp>/tools/ci/ (новый берёт разбор исходников у
check_layer_boundaries.py), рядом создаётся <tmp>/firmware/ с реестром и
модулем, который читает поля. Так проверяется и вычисление корня, и обход
файлов, а не только регулярные выражения.

Коды возврата сторожа: 0 — флаг совпадает с кодом, 1 — расхождение,
2 — проверить не удалось.

Запуск:
    tools/ci/test_check_unused_params.py
"""

import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.realpath(__file__))
GUARDS = ("check_unused_params.py", "check_layer_boundaries.py")

CLEAN, VIOLATION, BROKEN = 0, 1, 2

passed = failed = 0

# Двадцать прочитанных полей: меньше записей сторож считает нераспознанным
# реестром и отказывается проверять.
BASE_FIELDS = ["used_%02d" % i for i in range(20)]


def registry(extra=""):
    rows = ["    { { 0x%04X, S(%s), PARAM_U16, PARAM_FLAG_NONE, 0, 1023 }, \"%s\" },"
            % (0x0200 + i, name, name) for i, name in enumerate(BASE_FIELDS)]
    return ("#include \"cfg_params.h\"\n"
            "#define UNUSED PARAM_FLAG_UNUSED\n"
            "static const param_rom_t UTIL_ROM scalar_params[] = {\n"
            + "\n".join(rows) + "\n" + extra + "};\n")


def module(extra=""):
    reads = "\n".join("    v += s->%s;" % name for name in BASE_FIELDS)
    return ("#include \"cfg_settings.h\"\n"
            "int use(const settings_t *s) {\n    int v = 0;\n" + reads + "\n"
            + extra + "    return v;\n}\n")


def run(files, expected, title):
    global passed, failed
    tmp = tempfile.mkdtemp(prefix="unused_params_")
    try:
        os.makedirs(os.path.join(tmp, "tools", "ci"))
        for g in GUARDS:
            shutil.copy(os.path.join(HERE, g), os.path.join(tmp, "tools", "ci", g))
        os.makedirs(os.path.join(tmp, "firmware"))
        for name, text in files.items():
            with open(os.path.join(tmp, "firmware", name), "w", encoding="utf-8") as fh:
                fh.write(text)
        proc = subprocess.run(
            [sys.executable, "-I", os.path.join(tmp, "tools", "ci", GUARDS[0])],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        if proc.returncode == expected:
            passed += 1
            print("  ok   %s" % title)
        else:
            failed += 1
            print("  FAIL %s: код %d, ожидался %d\n%s"
                  % (title, proc.returncode, expected, proc.stdout))
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def main():
    flagged = ("    { { 0x0301, S(eps_kp), PARAM_I16, PARAM_FLAG_TYPE_MAX | UNUSED,"
               " -32768, 32767 }, \"eps_kp\" },\n")
    readonly = "    { { 0x020A, S(_pad1), PARAM_U8, PARAM_FLAG_READONLY, 0, 0 }, \"_pad1\" },\n"
    # Флаг на следующей строке и поле профиля — запись в два ряда
    wrapped = ("    { { 0x0109, P(pedal_curve), PARAM_U8, STOP_ONLY | PARAM_FLAG_ALLOW_FF\n"
               "                                 | UNUSED, 0, 2 }, \"pedal_curve\" },\n")

    run({"cfg_params.cpp": registry(flagged + readonly + wrapped),
         "app_use.cpp": module()},
        CLEAN, "флаг у непрочитанных, остальные читаются; «только чтение» не проверяется")

    run({"cfg_params.cpp": registry(flagged),
         "app_use.cpp": module("    v += s->eps_kp;\n")},
        VIOLATION, "поле с флагом читают — флаг устарел")

    run({"cfg_params.cpp": registry(flagged),
         "app_use.cpp": module("    v += p->pedal_curve;\n")},
        CLEAN, "чтение поля, которого нет в реестре, ни на что не влияет")

    run({"cfg_params.cpp": registry(wrapped),
         "svc_x.cpp": "int f(const drive_profile_t *p) { return p -> pedal_curve; }\n",
         "app_use.cpp": module()},
        VIOLATION, "перенесённый флаг распознан, чтение через ->  с пробелами найдено")

    missing = "    { { 0x0601, S(diff_gain), PARAM_U8, PARAM_FLAG_NONE, 0, 100 }, \"diff_gain\" },\n"
    run({"cfg_params.cpp": registry(missing), "app_use.cpp": module()},
        VIOLATION, "поле без флага не читает никто")

    run({"cfg_params.cpp": registry(missing),
         "app_use.cpp": module("    /* v += s->diff_gain; */\n"
                               "    const char *t = \"s->diff_gain\";\n    (void)t;\n")},
        VIOLATION, "обращение в комментарии и строке — не чтение")

    run({"cfg_params.cpp": registry(missing),
         "cfg_settings.cpp": "void d(settings_t *s) { s->diff_gain = 30; }\n",
         "app_use.cpp": module()},
        VIOLATION, "умолчание в cfg_settings.cpp — не чтение")

    run({"cfg_params.cpp": registry(missing),
         "EV_Controller.ino": "void setup() { int g = cfg->diff_gain; (void)g; }\n",
         "app_use.cpp": module()},
        CLEAN, "чтение в скетче .ino засчитывается")

    run({"app_use.cpp": module()}, BROKEN, "реестра нет — проверить не удалось")

    run({"cfg_params.cpp": "static const int x[] = { 1, 2, 3 };\n", "app_use.cpp": module()},
        BROKEN, "записи реестра не распознаны — проверить не удалось")

    print("\n  Results: %d passed, %d failed" % (passed, failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
