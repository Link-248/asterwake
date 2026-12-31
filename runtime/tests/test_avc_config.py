"""Host checks for the production Android AVC configuration and access-unit splitter."""
from pathlib import Path
import subprocess,sys,tempfile,unittest
INCLUDES = [f'-I{Path(__file__).resolve().parents[2] / d}' for d in ('runtime', '.')]   # where the C sources' includes start
SRC='runtime/media/movie_avc_android.c'
prelude=r'''
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#define LOG(...) ((void)0)
#define die(...) abort()
#define QMAX 16
typedef struct mavc mavc;
typedef void AMediaCodec;
#include "media/av_android.h"
void mavc_avcc(mavc *,const uint8_t *,size_t);
static int fails, checks;
#define TEST(cond) do { checks++; if (!(cond)) { if (fails < 12) fprintf(stderr,"failed line %d: %s\n",__LINE__,#cond); fails++; } } while (0)
'''
cases=r'''
static int match(const mavc *a) {
    return a->nsps == 4 && !memcmp(a->sps,"\x67\x42\x00\x1e",4)
        && a->npps == 2 && !memcmp(a->pps,"\x68\xc0",2);
}
static void packet(mavc *a, const uint8_t *data, size_t n) {
    au_ctx c = {a,0,0,0};
    SPLIT;
    TEST(c.picture && c.key && c.len == 6 && !memcmp(a->au,"\x00\x00\x00\x01\x65\x88",6));
}
int main(void) {
    const uint8_t annex[]={0,0,0,1,0x67,0x42,0,0x1e,0,0,1,0x68,0xc0,0,0};
    const uint8_t lengths[]={0,0,0,4,0x67,0x42,0,0x1e,0,0,0,2,0x68,0xc0};
    const uint8_t pic[]={0,0,0,1,0x65,0x88};
    const uint8_t idr[]={0,0,0,2,0x65,0x88};
    uint8_t record[]={1,0x42,0,0x1e,0xff,0xe1,0,4,0x67,0x42,0,0x1e,1,0,2,0x68,0xc0};
    mavc a={0};
    mavc_param_sets(&a,annex,sizeof annex); TEST(match(&a)); packet(&a,pic,sizeof pic);
    a.dirty=0; mavc_param_sets(&a,lengths,sizeof lengths); TEST(match(&a) && !a.dirty);
    packet(&a,idr,sizeof idr);
    free(a.au); a=(mavc){0};
    mavc_avcc(&a,record,sizeof record); TEST(match(&a)); packet(&a,idr,sizeof idr); free(a.au);
    a=(mavc){0};
    mavc_param_sets(&a,annex+4,4); mavc_param_sets(&a,annex+11,2); TEST(match(&a));
    for (unsigned width=1; width<=4; width*=2) {
        record[4]=(uint8_t)(0xfc+width-1);
        for (int direct=0;direct<2;direct++) {
            a=(mavc){0};
            (direct ? mavc_avcc : mavc_param_sets)(&a,record,sizeof record);
            TEST(match(&a) && a.dirty);
            packet(&a,idr+4-width,2+width);
            packet(&a,pic,sizeof pic);
            a.dirty=0; mavc_param_sets(&a,record,sizeof record); TEST(match(&a) && !a.dirty);
            free(a.au);
        }
    }
    a=(mavc){0};
    mavc_param_sets(&a,annex,sizeof annex); a.dirty=0;
    record[9]=0x64;
    for (size_t n=0;n<sizeof record;n++) {
        mavc_avcc(&a,record,n); TEST(match(&a) && !a.dirty);
        mavc_param_sets(&a,record,n); TEST(match(&a) && !a.dirty);
    }
    record[4]=0xfe; mavc_param_sets(&a,record,sizeof record); TEST(match(&a) && !a.dirty);
    record[4]=0xff; record[15]=0x65; mavc_avcc(&a,record,sizeof record); TEST(match(&a) && !a.dirty);
    record[15]=0x68; record[13]=0x7f; mavc_avcc(&a,record,sizeof record); TEST(match(&a) && !a.dirty);
    record[13]=0; mavc_avcc(&a,record,sizeof record); TEST(a.dirty && a.sps[1]==0x64);
    // A four-byte size of 0x00000102 must not become a three-byte start code.
    uint8_t long_nal[262]={0,0,1,2,0x65,0x88}; long_nal[261]=0x81;
    au_ctx c={&a,0,0,0}; const uint8_t *data=long_nal; size_t n=sizeof long_nal;
    SPLIT2;
    TEST(c.picture && c.len==262 && a.au[4]==0x65 && a.au[261]==0x81);
    // Only an IDR picture is a point a new decoder can start from.
    const uint8_t slice[]={0,0,0,1,0x41,0x88};
    c=(au_ctx){&a,0,0,0}; data=slice; n=sizeof slice;
    SPLIT2;
    TEST(c.picture && !c.key && c.len==6); free(a.au);
    printf("Android AVC config + access units %d checks, %d failures\n", checks, fails);
    return !!fails;
}
'''
def run(root):
    s=(root/SRC).read_text()
    struct=s[s.index('struct mavc {'):s.index('mavc *mavc_new(')]
    core=s[s.index('static void keep_ps('):s.index('static int open_codec(')]
    unit=s[s.index('typedef struct { mavc *a; size_t len;'):s.index('static int feed(')]
    split=s[s.index('int mavc_decode('):].split('au_ctx c = {a, 0, 0, 0}; ')[1].split(';')[0].replace('(size_t)n','n').replace('(p,','(data,')
    assert split.startswith('each_nal(') and 'au_add' in split,split
    test=cases.replace('SPLIT2;',split.replace('a->','a.')+';').replace('SPLIT;',split+';')
    with tempfile.TemporaryDirectory() as tmp:
        p=Path(tmp)/'test.c';p.write_text(prelude+struct+core+unit+test)
        exe=p.with_suffix('')
        subprocess.run(['clang','-std=c11','-O2','-Wall','-Wextra','-Werror',*INCLUDES, '-I',str(root/'runtime'),str(p),'-o',str(exe)],check=True)
        return subprocess.run([str(exe)]).returncode
class TestAndroidAvc(unittest.TestCase):
    def test_decoder_config(self):
        self.assertEqual(run(Path(__file__).resolve().parents[2]),0)
if __name__=='__main__':sys.exit(run(Path(sys.argv[1]) if len(sys.argv)>1 else Path(__file__).resolve().parents[2]))
