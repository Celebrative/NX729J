#include "Nx729jOledProtocol.h"
#include <assert.h>
int main(){uint32_t w[2];nx_oled_brightness_packet(0,w);assert(w[0]==0xc0390003&&w[1]==0xff000051);nx_oled_brightness_packet(0x123,w);assert(w[1]==0xff230151);nx_oled_brightness_packet(3515,w);assert(w[1]==0xffbb0d51);nx_oled_brightness_packet(65535,w);assert(w[1]==0xffbb0d51);}
