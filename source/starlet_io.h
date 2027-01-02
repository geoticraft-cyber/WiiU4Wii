#pragma once
#define FAT_CACHE 12, 16                                // pages, sectors each: opening a file looks through many small folders
#include <ogc/disc_io.h>
#include "mailbox.h"
typedef struct { u32 calls, bytes; u64 ticks; } MailStats;
extern MailStats g_mail;
extern const DISC_INTERFACE g_disk_sd, g_disk_usb;
int  remote(u32 *in);                                  // state and input of the Wii Remote, see PadShare (input.c)
bool input_ready(void);                                // a remote with a Nunchuk, or a GameCube pad
int input_kind(void);                                  // 1 Classic Controller (Pro), 2 Wii U Pro Controller, 0 neither
int  mail_aes(u32 phys, u32 len, const void *key, const void *iv);        // decrypts in place
int  mail_call(Mail *out, u32 op, u32 dev, u32 lba, u32 count, u32 phys);
void mail_final(u32 op) __attribute__((noreturn));

extern bool g_dead;                                    // fatal_show(): nobody waits for anything any more
