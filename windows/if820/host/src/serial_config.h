// SPDX-License-Identifier: GPL-3.0-only
#ifndef NTPODS_SERIAL_CONFIG_H
#define NTPODS_SERIAL_CONFIG_H
#include <Windows.h>
#include <stdio.h>
#include <stdbool.h>

// Apply after GetCommState: USB serial settings can survive a previous client
// or sleep. Neither protocol permits null stripping, substituted bytes, DSR
// gating, or software flow control. XON and XOFF must differ even when disabled
// (SetCommState's documented validation rule).
static inline void serial_binary_configure(DCB *dcb, DWORD baud, bool cts_flow) {
    dcb->DCBlength=sizeof(*dcb); dcb->BaudRate=baud;
    dcb->ByteSize=8; dcb->Parity=NOPARITY; dcb->StopBits=ONESTOPBIT;
    dcb->fBinary=TRUE; dcb->fParity=FALSE;
    dcb->fOutxCtsFlow=cts_flow; dcb->fOutxDsrFlow=FALSE;
    dcb->fDtrControl=DTR_CONTROL_ENABLE;
    dcb->fRtsControl=cts_flow?RTS_CONTROL_HANDSHAKE:RTS_CONTROL_ENABLE;
    dcb->fDsrSensitivity=FALSE; dcb->fNull=FALSE; dcb->fErrorChar=FALSE;
    dcb->fOutX=FALSE; dcb->fInX=FALSE; dcb->fTXContinueOnXoff=TRUE;
    dcb->fAbortOnError=FALSE; dcb->fDummy2=0;
    dcb->wReserved=dcb->wReserved1=0;
    dcb->XonChar=0x11; dcb->XoffChar=0x13;
    dcb->XonLim=dcb->XoffLim=256;
    dcb->ErrorChar=dcb->EofChar=dcb->EvtChar=0;
}

// Fixed ASCII fields only: the daemon allowlists these startup errors while
// draining all other stderr. Never include a path, peer address or payload.
// Capture the original error before calling this (cleanup can overwrite it).
static inline void serial_startup_error(const char *component, const char *operation, DWORD error) {
    fprintf(stderr,"NTPODS_STARTUP_ERROR component=%s operation=%s win32=%lu\n",component,operation,error);
    fflush(stderr);
    SetLastError(error);
}
int serial_config_self_test(void);
#endif
