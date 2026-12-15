#!/usr/bin/env python3
"""Compare the C6 encoder against the pinned Morse Linux bandwidth table."""
import os,pathlib,re,subprocess,tempfile
root=pathlib.Path(__file__).resolve().parents[1]
reference=(pathlib.Path(os.environ['MORSE_DRIVER_REFERENCE'])/'dot11ah/dot11ah.h').read_text()
constants=re.search(r'enum ieee80211ah_s1g_fc_bss_bw \{.*?\};',reference,re.S).group()
table=re.search(r'static const int\s+ieee80211ah_s1g_fc_bss_bw_lookup\[17\]\[17\] = \{.*?\n\};',reference,re.S).group()
header=root/'components/halow/components/mm-iot-sdk/framework/morselib/src/umac/mesh/mesh_channel.h'
source='#include <stdio.h>\n#include "'+str(header)+'"\n'+constants+'\n'+table+r"""
int main(void) {
    unsigned cases=0;
    for (unsigned p=1; p<=2; ++p) {
        for (unsigned op=p; op<=16; op*=2) {
            unsigned expected=ieee80211ah_s1g_fc_bss_bw_lookup[p][op];
            unsigned actual=mesh_beacon_bss_bw_bits(p,op);
            if (actual!=expected) {
                fprintf(stderr,"primary %u operating %u: %04x != Linux %04x\n",p,op,actual,expected);
                return 1;
            }
            cases++;
        }
    }
    printf("PASS: %u primary/operating encodings match Morse Linux 1.16.4\n",cases);
    return 0;
}
"""
with tempfile.TemporaryDirectory(prefix='c6-channel-') as tmp:
    c=pathlib.Path(tmp)/'test.c'; c.write_text(source)
    exe=pathlib.Path(tmp)/'test'
    subprocess.run(['cc','-std=c11','-Wall','-Wextra','-Werror',str(c),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
