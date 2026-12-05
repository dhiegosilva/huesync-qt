/* Spike: grab one frame of a Wayland output with ext-image-copy-capture-v1 (no portal, no dialog).
 * Build: see build.sh. Usage: ./capture [output-name] > frame.ppm */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <wayland-client.h>
#include "ext-image-capture-source-v1-client.h"
#include "ext-image-copy-capture-v1-client.h"

static struct wl_shm *shm;
static struct ext_output_image_capture_source_manager_v1 *src_mgr;
static struct ext_image_copy_capture_manager_v1 *cap_mgr;
static struct { struct wl_output *o; char name[64]; } outs[8];
static int nouts;
static uint32_t bw, bh, bfmt; static int have_fmt, session_done, frame_done, frame_failed;

static void out_geometry(void*d,struct wl_output*o,int32_t x,int32_t y,int32_t pw,int32_t ph,int32_t sp,const char*mk,const char*md,int32_t t){}
static void out_mode(void*d,struct wl_output*o,uint32_t f,int32_t w,int32_t h,int32_t r){}
static void out_done(void*d,struct wl_output*o){}
static void out_scale(void*d,struct wl_output*o,int32_t s){}
static void out_name(void*d,struct wl_output*o,const char*n){ for(int i=0;i<nouts;i++) if(outs[i].o==o) snprintf(outs[i].name,64,"%s",n); }
static void out_desc(void*d,struct wl_output*o,const char*n){}
static const struct wl_output_listener out_l={out_geometry,out_mode,out_done,out_scale,out_name,out_desc};

static void reg_global(void*d,struct wl_registry*r,uint32_t id,const char*i,uint32_t v){
  fprintf(stderr,"global %s v%u\n",i,v);
  if(!strcmp(i,"wl_shm")) shm=wl_registry_bind(r,id,&wl_shm_interface,1);
  else if(!strcmp(i,"wl_output")&&nouts<8){ outs[nouts].o=wl_registry_bind(r,id,&wl_output_interface,v>4?4:v); outs[nouts].name[0]=0; wl_output_add_listener(outs[nouts].o,&out_l,NULL); nouts++; }
  else if(!strcmp(i,ext_output_image_capture_source_manager_v1_interface.name)) src_mgr=wl_registry_bind(r,id,&ext_output_image_capture_source_manager_v1_interface,1);
  else if(!strcmp(i,ext_image_copy_capture_manager_v1_interface.name)) cap_mgr=wl_registry_bind(r,id,&ext_image_copy_capture_manager_v1_interface,1);
}
static void reg_remove(void*d,struct wl_registry*r,uint32_t id){}
static const struct wl_registry_listener reg_l={reg_global,reg_remove};

static void s_size(void*d,struct ext_image_copy_capture_session_v1*s,uint32_t w,uint32_t h){bw=w;bh=h;}
static void s_shm(void*d,struct ext_image_copy_capture_session_v1*s,uint32_t f){ if(!have_fmt||f==WL_SHM_FORMAT_XRGB8888||f==WL_SHM_FORMAT_ARGB8888){bfmt=f;have_fmt=1;} }
static void s_dmadev(void*d,struct ext_image_copy_capture_session_v1*s,struct wl_array*a){}
static void s_dmafmt(void*d,struct ext_image_copy_capture_session_v1*s,uint32_t f,struct wl_array*a){}
static void s_done(void*d,struct ext_image_copy_capture_session_v1*s){session_done=1;}
static void s_stopped(void*d,struct ext_image_copy_capture_session_v1*s){}
static const struct ext_image_copy_capture_session_v1_listener s_l={s_size,s_shm,s_dmadev,s_dmafmt,s_done,s_stopped};

static void f_transform(void*d,struct ext_image_copy_capture_frame_v1*f,uint32_t t){}
static void f_damage(void*d,struct ext_image_copy_capture_frame_v1*f,int32_t x,int32_t y,int32_t w,int32_t h){}
static void f_time(void*d,struct ext_image_copy_capture_frame_v1*f,uint32_t a,uint32_t b,uint32_t c){}
static void f_ready(void*d,struct ext_image_copy_capture_frame_v1*f){frame_done=1;}
static void f_failed(void*d,struct ext_image_copy_capture_frame_v1*f,uint32_t r){frame_failed=r?r:1;frame_done=1;}
static const struct ext_image_copy_capture_frame_v1_listener f_l={f_transform,f_damage,f_time,f_ready,f_failed};

int main(int argc,char**argv){
  const char*want=argc>1?argv[1]:NULL;
  struct wl_display*dp=wl_display_connect(NULL); if(!dp){fprintf(stderr,"no wayland\n");return 1;}
  struct wl_registry*reg=wl_display_get_registry(dp); wl_registry_add_listener(reg,&reg_l,NULL);
  wl_display_roundtrip(dp); wl_display_roundtrip(dp);
  if(!shm||!src_mgr||!cap_mgr){fprintf(stderr,"compositor lacks ext-image-copy-capture (shm=%p src=%p cap=%p)\n",(void*)shm,(void*)src_mgr,(void*)cap_mgr);return 2;}
  struct wl_output*out=NULL; for(int i=0;i<nouts;i++){fprintf(stderr,"output %s\n",outs[i].name); if(!out&&(!want||!strcmp(want,outs[i].name))) out=outs[i].o;}
  if(!out){fprintf(stderr,"output not found\n");return 3;}
  struct ext_image_capture_source_v1*src=ext_output_image_capture_source_manager_v1_create_source(src_mgr,out);
  struct ext_image_copy_capture_session_v1*ses=ext_image_copy_capture_manager_v1_create_session(cap_mgr,src,0);
  ext_image_copy_capture_session_v1_add_listener(ses,&s_l,NULL);
  while(!session_done) if(wl_display_dispatch(dp)<0) return 4;
  fprintf(stderr,"buffer %ux%u format 0x%x\n",bw,bh,bfmt);
  size_t stride=bw*4,size=stride*bh; int fd=memfd_create("cap",0); ftruncate(fd,size);
  void*map=mmap(NULL,size,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
  struct wl_shm_pool*pool=wl_shm_create_pool(shm,fd,size);
  struct wl_buffer*buf=wl_shm_pool_create_buffer(pool,0,bw,bh,stride,bfmt);
  int n=argc>2?atoi(argv[2]):60; struct timespec t0,t1; clock_gettime(CLOCK_MONOTONIC,&t0);
  double sr=0,sg=0,sb=0; int ok=0;
  for(int k=0;k<n;k++){
    frame_done=0; frame_failed=0;
    struct ext_image_copy_capture_frame_v1*fr=ext_image_copy_capture_session_v1_create_frame(ses);
    ext_image_copy_capture_frame_v1_add_listener(fr,&f_l,NULL);
    ext_image_copy_capture_frame_v1_attach_buffer(fr,buf);
    ext_image_copy_capture_frame_v1_damage_buffer(fr,0,0,bw,bh);
    ext_image_copy_capture_frame_v1_capture(fr);
    while(!frame_done) if(wl_display_dispatch(dp)<0) return 5;
    if(frame_failed){fprintf(stderr,"frame failed: %d\n",frame_failed);return 6;}
    ext_image_copy_capture_frame_v1_destroy(fr);
    ok++;
    if(k==n-1){ /* mean colour of a 64x64 grid of samples, 8-bit per channel, no pixels leave the process */
      uint32_t *p=map; int cnt=0;
      for(uint32_t y=0;y<bh;y+=bh/64) for(uint32_t x=0;x<bw;x+=bw/64){
        uint32_t v=p[(size_t)y*bw+x];
        if(bfmt==0x30335258||bfmt==0x30334241){ sr+=((v>>20)&1023)>>2; sg+=((v>>10)&1023)>>2; sb+=(v&1023)>>2; }
        else { sr+=(v>>16)&255; sg+=(v>>8)&255; sb+=v&255; }
        cnt++; }
      sr/=cnt; sg/=cnt; sb/=cnt; }
  }
  clock_gettime(CLOCK_MONOTONIC,&t1);
  double dt=(t1.tv_sec-t0.tv_sec)+(t1.tv_nsec-t0.tv_nsec)/1e9;
  printf("%d frames in %.2fs = %.1f fps, %.1f ms/frame; mean RGB(8bit of raw)=%.0f,%.0f,%.0f\n",ok,dt,ok/dt,1000*dt/ok,sr,sg,sb);
  return 0;
}
