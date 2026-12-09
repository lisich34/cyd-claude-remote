#pragma once
#include <stdbool.h>
#include "cJSON.h"

void net_start(void);
bool net_is_online(void);
// Signs and sends; takes ownership of msg. Safe from any task. Returns false if offline.
bool net_send(cJSON *msg);
bool net_send_decide(const char *id, const char *decision);
bool net_send_prompt(const char *txt);
bool net_send_macro(const char *id);
bool net_send_simple(const char *type);           // "stop", "sess_list"
bool net_send_project(int i);
bool net_send_sess(const char *id);
// Settings changed (bridge IP, re-pair): drop the connection and start over.
void net_reconnect(void);
void net_forget_pairing(void);
const char *net_bridge_name(void);
const char *net_bridge_addr(void);
