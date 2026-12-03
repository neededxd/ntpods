// SPDX-License-Identifier: GPL-3.0-only
#include "serial_config.h"
#include <assert.h>
#include <string.h>

int serial_config_self_test(void) {
    // Both zero/equal XON-XOFF values and dirty inherited DCB flags must become
    // a valid binary session. No serial handle or live device is opened here.
    const unsigned fills[]={0,0xff};
    for(unsigned i=0;i<2;++i) {
        DCB dcb;memset(&dcb,fills[i],sizeof(dcb));
        serial_binary_configure(&dcb,3000000,false);
        assert(dcb.DCBlength==sizeof(dcb)&&dcb.BaudRate==3000000);
        assert(dcb.ByteSize==8&&dcb.Parity==NOPARITY&&dcb.StopBits==ONESTOPBIT);
        assert(dcb.fBinary&&!dcb.fParity&&!dcb.fNull&&!dcb.fErrorChar&&!dcb.fDsrSensitivity);
        assert(!dcb.fOutxCtsFlow&&!dcb.fOutxDsrFlow&&!dcb.fInX&&!dcb.fOutX&&!dcb.fAbortOnError);
        assert(dcb.fDtrControl==DTR_CONTROL_ENABLE&&dcb.fRtsControl==RTS_CONTROL_ENABLE);
        assert(dcb.XonChar==0x11&&dcb.XoffChar==0x13&&dcb.XonChar!=dcb.XoffChar);
        assert(!dcb.fDummy2&&!dcb.wReserved&&!dcb.wReserved1);
        assert(dcb.XonLim&&dcb.XoffLim);
        DCB expected=dcb;serial_binary_configure(&dcb,3000000,false);
        assert(!memcmp(&dcb,&expected,sizeof(dcb)));
        serial_binary_configure(&dcb,115200,true);
        assert(dcb.BaudRate==115200&&dcb.fOutxCtsFlow&&dcb.fRtsControl==RTS_CONTROL_HANDSHAKE);
    }
    puts("Serial configuration: dirty/zero inherited settings, binary bytes, XON-XOFF validation and repeat opens PASS");
    return 0;
}
