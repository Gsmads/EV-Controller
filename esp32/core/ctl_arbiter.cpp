/**
 * @file ctl_arbiter.cpp
 * @brief Один управляющий клиент (ADR-0041) — сторона ESP32
 */
#include "ctl_arbiter.h"
#include "app_protocol.h"

#include <string.h>

typedef struct {
    uint8_t cmd;
    uint8_t cls;
} ctl_rule_t;

/* Кто какую команду может слать. Сверяется с мостом
   (server.py CONTROL_COMMANDS и ANYONE_COMMANDS) сторожем
   esp32/tests/check_arbiter_vs_bridge.py. Тормоз — только от управляющего:
   чужая вкладка, отпуская свой тормоз, слала бы ноль и снимала бы тормоз
   управляющей (ADR-0041). */
static const ctl_rule_t RULES[] = {
    { CMD_SET_GAS_VIRTUAL,   CTL_CONTROL  },
    { CMD_SET_BRAKE_VIRTUAL, CTL_CONTROL  },
    { CMD_SET_MODE,          CTL_CONTROL  },
    { CMD_EMERGENCY_STOP,    CTL_ANYONE   },
    { CMD_RELEASE_CTRL,      CTL_CONTROL  },
    { CMD_ESTOP_RELEASE,     CTL_CONTROL  },
    { CMD_UNLOCK,            CTL_CONTROL  },   /* ADR-0048: решает, поедет ли машина */
    { CMD_LOCK,              CTL_CONTROL  },
    { CMD_LINK_STATUS,       CTL_INTERNAL },
    { CMD_SET_PARAM,         CTL_CONTROL  },
    { CMD_SAVE_SETTINGS,     CTL_CONTROL  },
    { CMD_RESET_DEFAULTS,    CTL_CONTROL  },
    { CMD_RESET_ODOMETER,    CTL_CONTROL  },
    { CMD_GET_PARAM,         CTL_ANYONE   },
    { CMD_GET_TELEMETRY,     CTL_ANYONE   },
    { CMD_SET_TELEM_RATE,    CTL_CONTROL  },
    { CMD_BENCH_OUTPUTS,     CTL_CONTROL  },
    { CMD_PING,              CTL_ANYONE   },
};
#define RULE_COUNT ((uint8_t)(sizeof(RULES) / sizeof(RULES[0])))

static_assert(RULE_COUNT <= 32, "номер правила должен влезать в refused_at и биты refused_seen");

/** Номер правила команды; RULE_COUNT — команды нет */
static uint8_t rule_of(uint8_t cmd)
{
    for (uint8_t i = 0; i < RULE_COUNT; i++) {
        if (RULES[i].cmd == cmd) return i;
    }
    return RULE_COUNT;
}

uint8_t ctl_class_of(uint8_t cmd)
{
    uint8_t r = rule_of(cmd);
    return (r < RULE_COUNT) ? RULES[r].cls : (uint8_t)CTL_UNKNOWN;
}

void ctl_init(ctl_arbiter_t *a)
{
    memset(a, 0, sizeof(*a));
    a->controller = CTL_NOBODY;
}

uint8_t ctl_check(ctl_arbiter_t *a, uint8_t client, uint8_t cmd, uint32_t now_ms, uint8_t *changed)
{
    if (changed) *changed = 0;
    uint8_t r = rule_of(cmd);
    if (r >= RULE_COUNT || client >= CTL_MAX_CLIENTS) return CTL_DROP;

    switch (RULES[r].cls) {
    case CTL_ANYONE:
        return CTL_FORWARD;
    case CTL_CONTROL:
        if (a->controller == CTL_NOBODY) {
            a->controller = client;              /* свободно — первая команда берёт */
            if (changed) *changed = 1;
            return CTL_FORWARD;
        }
        if (a->controller == client) return CTL_FORWARD;
        /* Чужое управление: отказ, но не чаще раза в секунду на команду */
        if ((a->refused_seen[client] & ((uint32_t)1u << r)) &&
            (uint32_t)(now_ms - a->refused_at[client][r]) < CTL_REFUSAL_REPEAT_MS) {
            return CTL_REFUSE_QUIET;
        }
        a->refused_seen[client] |= (uint32_t)1u << r;
        a->refused_at[client][r] = now_ms;
        return CTL_REFUSE;
    default:
        return CTL_DROP;                         /* LINK_STATUS шлёт только ESP32 */
    }
}

uint8_t ctl_take(ctl_arbiter_t *a, uint8_t client)
{
    if (client >= CTL_MAX_CLIENTS || a->controller == client) return 0;
    a->controller = client;
    return 1;
}

uint8_t ctl_client_gone(ctl_arbiter_t *a, uint8_t client)
{
    if (client >= CTL_MAX_CLIENTS) return 0;
    a->refused_seen[client] = 0;
    if (a->controller != client) return 0;
    a->controller = CTL_NOBODY;
    return 1;
}

uint8_t ctl_controller(const ctl_arbiter_t *a)
{
    return a->controller;
}
