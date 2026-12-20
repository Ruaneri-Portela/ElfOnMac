#ifndef FAKE_GLXEXT_H
#define FAKE_GLXEXT_H
typedef int (*PFNGLXGETSWAPINTERVALMESAPROC)(void);
int glXGetSwapIntervalMESA(void);
int glXSwapIntervalMESA(unsigned int);
int glXSwapIntervalSGI(int);
void glXSwapIntervalEXT(void*,unsigned long,int);
#define GLX_SWAP_INTERVAL_EXT 0x20F1
#define GLX_EXCHANGEABLE_WITH_VISUAL_EXT 0x20F2
#define GLX_EXT_swap_control 1
#define GLX_MESA_swap_control 1
#define GLX_SGI_swap_control 1
#endif
