// Khoa va dia chi may chu rieng: KHONG ghi vao file nay.
// Chep aimaker_secrets_local.h.example thanh aimaker_secrets_local.h (da nam trong .gitignore) roi dien vao do.
// De trong thi firmware van build va chay, chi tinh nang tuong ung bao loi.
#pragma once

#if __has_include("aimaker_secrets_local.h")
#include "aimaker_secrets_local.h"
#endif

#ifndef AIMAKER_ZING_API_KEY
#define AIMAKER_ZING_API_KEY ""   // tim va phat nhac Zing MP3
#endif
#ifndef AIMAKER_ZING_SECRET
#define AIMAKER_ZING_SECRET ""
#endif
#ifndef AIMAKER_RADIO_URL
#define AIMAKER_RADIO_URL ""      // may chu radio, ket thuc bang dau /
#endif
