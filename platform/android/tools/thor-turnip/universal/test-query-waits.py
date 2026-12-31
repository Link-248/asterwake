"""Check query ordering on the host. Pass the patched source tree from build-universal.sh."""
from pathlib import Path
import subprocess
import sys
import tempfile

root = Path(sys.argv[1]) / 'src/freedreno/vulkan'


def read(file, start, end):
    text = (root / file).read_text()
    pos = text.index(start)
    return text[pos:text.index(end, pos)]


code=r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
enum chip{A6XX=6,A7XX,A8XX};
enum{VK_COMMAND_BUFFER_LEVEL_PRIMARY,SECONDARY,CP_WAIT_FOR_IDLE,CP_BARRIER,CP_MEM_WRITE};
struct tu_cs {unsigned waits=0,barriers=0,available=0;};
struct tu_render_pass_state {bool occlusion_wait_pending=false,occlusion_epilogue_wfi=false;};
struct fd_dev_info {enum chip chip;struct {bool has_event_write_sample_count;} props;};
struct phys {fd_dev_info* info;unsigned oq_wfi;};
struct dev {phys*physical_device;};
struct cmd_t {dev*device;struct {int level;} vk{};struct {bool pass=true,predication_active=false;tu_render_pass_state rp{};}state{};tu_cs draw_epilogue_cs{};};
void tu_cs_emit(tu_cs*,int n){assert(n==1);}
void tu_cs_emit_pkt7(tu_cs*c,int p,int){
 if(p==CP_WAIT_FOR_IDLE)c->waits++;
 if(p==CP_BARRIER){assert(c->barriers<c->waits);c->barriers++;}
 if(p==CP_MEM_WRITE)c->available++;
}
bool sysmem=false;
#define TU_DEBUG(X) sysmem
bool debug_get_bool_option(const char*,bool def){return def;}
'''+read('tu_device.cc','static bool\ntu_supports_oq_wfi','\n}\n\nstatic void\n')+'''
}
'''+read('tu_cs.h','static inline void\ntu_cs_emit_wfi(struct tu_cs *cs)\n{','static inline void\ntu_cs_emit_qw(')+'''
template <chip CHIP>void query(cmd_t*cmdbuf,tu_cs*cs){bool pass=cmdbuf->state.pass;
 {
'''+read('tu_query_pool.cc','      const unsigned mode = cmdbuf->device->physical_device->oq_wfi;', '   tu_cs_emit_qw(cs, available_iova);')+'''
}
template <chip CHIP>void predicate(cmd_t*cmd,tu_cs*cs){
'''+read('tu_cmd_buffer.cc','   if (cmd->state.pass && cmd->state.rp.occlusion_wait_pending)', '   /* Wait for any writes to the predicate')+'''
}
void join(cmd_t*cmd,tu_cs*cs,tu_render_pass_state*src){
'''+read('tu_cmd_buffer.cc','   struct tu_render_pass_state *dst = &cmd->state.rp;\n   /* An appended stream','   dst->xfb_used')+'''
}
template <chip CHIP> void cases(){
 fd_dev_info info={CHIP,{true}};phys hw={&info,2};dev dev1={&hw};
 setenv("TU_OQ_WFI","2",1);assert(tu_oq_wfi_mode(&info)==2);
 info.props.has_event_write_sample_count=false;assert(tu_oq_wfi_mode(&info)==0);info.props.has_event_write_sample_count=true;
 for (unsigned mode=0;mode<3;mode++)for(int mask=0;mask<16;mask++){
  hw.oq_wfi=mode;
  cmd_t c={&dev1};tu_cs cs={};auto &ep=c.draw_epilogue_cs;
  c.vk.level=mask&1;c.state.pass=mask&2;c.state.predication_active=mask&4;sysmem=mask&8;
  bool batch=(mask&7)==2 && (mode==2||(mode==1&&sysmem));
  for(unsigned i=1;i<=290;i++){
   query<CHIP>(&c,&cs);
   assert(ep.available+cs.available==i);
   assert(cs.waits==(batch?0:i)&&ep.waits==unsigned(batch));
   assert(cs.barriers+ep.barriers==(CHIP==A8XX?cs.waits+ep.waits:0));
  }
  predicate<CHIP>(&c,&cs);predicate<CHIP>(&c,&cs);
  assert(cs.waits==(batch?1:290));
  if(batch){
   query<CHIP>(&c,&cs);
   tu_render_pass_state src{true,true};
   join(&c,&cs,&src);assert(cs.waits==2);
   predicate<CHIP>(&c,&cs);assert(cs.waits==3);
   assert(cs.barriers==(CHIP==A8XX?3:0));
  }
 }
}
int main(){cases<A7XX>();cases<A8XX>();fd_dev_info bad={A6XX,{true}};assert(tu_oq_wfi_mode(&bad)==0);puts("PASS 96 driver cases, each 290 query ends. Batched primary 1 wait vs stock 290. A8 barriers, mixed predicate, secondary and join ordering OK.");}
'''
with tempfile.TemporaryDirectory() as tmp:
    source = Path(tmp) / 'waits.cc'
    binary = source.with_suffix('')
    source.write_text(code)
    subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-O2', source, '-o', binary], check=True)
    subprocess.run([binary], check=True)
