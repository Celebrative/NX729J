#include "Nx729jDisplayResources.h"
#include <assert.h>
int main(){
 assert(nx_display_autorefresh_every_te(0x80000002)==0x80000001);
 assert(nx_display_autorefresh_every_te(0x80000004)==0x80000001);
 assert(nx_display_autorefresh_every_te(0x80000001)==0x80000001);
 assert(nx_display_autorefresh_every_te(2)==2);
 assert(nx_display_autorefresh_every_te(0x80010002)==0x80010002);
 assert(nx_display_autorefresh_every_te(0x80000000)==0x80000000);

 NxDisplayPipe p[2]={{2480u<<16|558,0,0xb8000000,4480},{2480u<<16|558,558,0xb8000000,4480}};
 assert(nx_display_pipe_mask(0xb8000000,4480,1,8,p)==3);
 assert(nx_display_pipe_mask(0xb8000000,4480,1,0,p)==1);
 p[0].size=2480u<<16|1116;assert(nx_display_pipe_mask(0xb8000000,4480,1,0,p)==1);
 p[1].address+=4;assert(nx_display_pipe_mask(0xb8000000,4480,1,8,p)==0);
 p[1].address-=4;p[1].xy=1000;assert(nx_display_pipe_mask(0xb8000000,4480,1,8,p)==0);
 assert(nx_display_pipe_mask(0xb8000000,4000,1,0,p)==0);
 assert(nx_display_pipe_mask(0xb8000000,4480,0,0,p)==0);
}
