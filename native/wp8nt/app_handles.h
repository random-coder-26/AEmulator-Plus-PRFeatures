#pragma once
/* IDs stay unique until reboot, including every package compiler invocation. */
#define APP_MAX 512u
#define APP_HANDLE_BASE 0x30000u
#define APP_THREAD_BASE (APP_HANDLE_BASE+APP_MAX*8)
#define APP_DUP 0x32000u
