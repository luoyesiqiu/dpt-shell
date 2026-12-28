//
// Created by luoyesiqiu
//

#ifndef DPT_DPT_HOOK_H
#define DPT_DPT_HOOK_H
#include <iostream>
#include <cstdint>
#include <sys/mman.h>
#include <android/api-level.h>
#include <cstdint>
#include "dpt_util.h"
#include "dpt.h"
#include "dex/dex_file.h"
#include "common/dpt_log.h"
#include "common/dpt_macro.h"
#include "common/obfuscate.h"
#include "dobby.h"


void dpt_hook();

bool hook_LoadClass();
bool hook_DefineClass();
void hook_mmap();
void hook_execve();
void hook_write();
#endif //DPT_DPT_HOOK_H
