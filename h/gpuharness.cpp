// Linux test harness: renders frames from every theme engine to PNG.
#include "../fxthemes.h"
#include <cstdlib>
#include <png.h>
#include <sys/stat.h>
bool platReadFile(const std::string& p, std::string& out){FILE*f=fopen(p.c_str(),"rb");if(!f)return false;char b[65536];size_t n;out.clear();while((n=fread(b,1,sizeof b,f))>0)out.append(b,n);fclose(f);return true;}
bool platIsDir(const std::string& p){struct stat s;return !stat(p.c_str(),&s)&&S_ISDIR(s.st_mode);}
bool platIsFile(const std::string& p){struct stat s;return !stat(p.c_str(),&s)&&S_ISREG(s.st_mode);}
bool platLoadImage(const std::string& p, Image& out){
  png_image im; memset(&im,0,sizeof im); im.version=PNG_IMAGE_VERSION;
  if(!png_image_begin_read_from_file(&im,p.c_str())) return false;
  im.format=PNG_FORMAT_BGRA; std::vector<uint8_t> buf(PNG_IMAGE_SIZE(im));
  if(!png_image_finish_read(&im,nullptr,buf.data(),0,nullptr)) return false;
  out.alloc(im.width,im.height);
  for(size_t i=0;i<out.px.size();i++){RGBA c{buf[i*4+2],buf[i*4+1],buf[i*4],buf[i*4+3]}; out.px[i]=premul(c);}
  return true;}
bool platDecodeImage(const void* data,size_t n,Image& out){
  png_image im; memset(&im,0,sizeof im); im.version=PNG_IMAGE_VERSION;
  if(!png_image_begin_read_from_memory(&im,data,n)) return false;
  im.format=PNG_FORMAT_BGRA; std::vector<uint8_t> buf(PNG_IMAGE_SIZE(im));
  if(!png_image_finish_read(&im,nullptr,buf.data(),0,nullptr)) return false;
  out.alloc(im.width,im.height);
  for(size_t i=0;i<out.px.size();i++){RGBA c{buf[i*4+2],buf[i*4+1],buf[i*4],buf[i*4+3]}; out.px[i]=premul(c);}
  return true;}
bool platAccentColor(RGBA&){return false;}
bool platAppsLight(){return true;}
int platWinBuild(){return 22621;}
static int fh(const FontSpec& f,int dpi){ return (int)std::lround((f.tiny?13:16)*f.scale*dpi/96.0); }
int platTextHeight(const FontSpec& f,int dpi){return fh(f,dpi);}
int platTextWidth(const std::wstring& s,const FontSpec& f,int dpi){return (int)(s.size()*std::max(1,fh(f,dpi)*(f.bold?9:8)/16));}
void platDrawText(Surface& s,const std::wstring& t,const FontSpec& f,int dpi,IRect box,RGBA c,bool){
  int h=fh(f,dpi), cw=std::max(1,h*(f.bold?9:8)/16), y=box.t+(box.h()-h)/2; Surface cs=s.clipped(box);
  for(size_t i=0;i<t.size();i++){ if(t[i]==L' ')continue; int x=box.l+(int)i*cw; fill(cs,IRect{x+1,y+h/4,x+cw-1,y+h*3/4+(f.bold?1:0)},premul(c)); }
}
void platDrawIcon(Surface& s,void*,IRect b,int alpha){ fill(s,b,scale8(premul(RGBA{0x20,0xa0,0x40,255}),alpha)); IRect i{b.l+b.w()/4,b.t+b.h()/4,b.r-b.w()/4,b.b-b.h()/4}; fill(s,i,scale8(premul(RGBA{255,255,255,255}),alpha)); }

static void savePng(const char* path, Image& im){
  std::vector<uint8_t> buf(im.px.size()*4);
  for(size_t i=0;i<im.px.size();i++){uint32_t p=im.px[i];buf[i*4]=p>>16;buf[i*4+1]=p>>8;buf[i*4+2]=p;buf[i*4+3]=255;}
  png_image o; memset(&o,0,sizeof o); o.version=PNG_IMAGE_VERSION; o.width=im.w;o.height=im.h;o.format=PNG_FORMAT_RGBA;
  png_image_write_to_file(&o,path,0,buf.data(),0,nullptr);
}

// ---- GPU reference rendering
struct W { int x,y,w,h; bool active,resizable,minmax,icon,maxd; const wchar_t* title; int hover; bool minEn=true; };

static void boxBlur(std::vector<float>& px, int w, int h, int r) { // premultiplied-free RGB floats, 3 channels
  std::vector<float> tmp(px.size());
  for (int pass = 0; pass < 3; pass++) {
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) for (int c = 0; c < 3; c++) {
      double s = 0; for (int k = -r; k <= r; k++) s += px[((size_t)y*w + std::clamp(x+k,0,w-1))*3+c];
      tmp[((size_t)y*w+x)*3+c] = (float)(s/(2*r+1)); }
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) for (int c = 0; c < 3; c++) {
      double s = 0; for (int k = -r; k <= r; k++) s += tmp[((size_t)std::clamp(y+k,0,h-1)*w + x)*3+c];
      px[((size_t)y*w+x)*3+c] = (float)(s/(2*r+1)); }
  }
}

int main(int argc,char**argv){
  std::string dir=argv[1], outp=argv[2]; int dpi=argc>3?atoi(argv[3]):96;
  std::string err; auto eng=loadThemeEngine(dir,"",err);
  if(!eng){ printf("FAIL %s\n  %s\n",dir.c_str(),err.c_str()); return 1; }
  double ds=dpi/96.0; int CW=(int)(760*ds), CH=(int)(330*ds);
  // a busy backdrop so the blur shows
  std::vector<float> bg((size_t)CW*CH*3);
  for(int y=0;y<CH;y++) for(int x=0;x<CW;x++){
    float u=(float)x/CW, v=(float)y/CH; bool stripe=(((x+y)/(int)(24*ds))&1);
    float* p=&bg[((size_t)y*CW+x)*3]; p[0]=stripe?0.95f:0.15f+0.3f*u; p[1]=stripe?0.7f:0.35f+0.3f*v; p[2]=stripe?0.1f:0.65f; }
  std::vector<float> blurred=bg; boxBlur(blurred,CW,CH,(int)(8*ds));
  auto toImage=[&](const std::vector<float>& f){ Image im; im.alloc(CW,CH); for(size_t i=0;i<im.px.size();i++){ auto q=[&](float c){return (uint32_t)std::lround(std::clamp(c,0.f,1.f)*255);}; im.px[i]=0xff000000u|(q(f[i*3])<<16)|(q(f[i*3+1])<<8)|q(f[i*3+2]);} return im; };
  Image left=toImage(bg), right=toImage(bg);
  Surface ls=surfaceOf(left);
  std::vector<float> rc((size_t)CW*CH*4); for(size_t i=0;i<(size_t)CW*CH;i++){ rc[i*4]=bg[i*3]; rc[i*4+1]=bg[i*3+1]; rc[i*4+2]=bg[i*3+2]; rc[i*4+3]=1; }
  W wins[]={ {20,50,340,110,true,true,true,true,false,L"Active window title",P_NONE},
             {400,50,340,110,false,true,true,true,false,L"Inactive window",P_NONE},
             {20,230,250,70,true,false,false,false,false,L"Dialog",P_CLOSE},
             {300,230,210,70,true,true,true,true,false,L"Hover max",P_MAX,false},
             {540,230,200,70,false,false,false,false,false,L"Inactive dlg",P_NONE} };
  int fail=0;
  for(const W& w: wins){
    FrameIn in; in.dpi=dpi; in.nativeTitleH=(int)std::lround(31*ds);
    in.inner=IRect{(int)(w.x*ds),(int)(w.y*ds),(int)((w.x+w.w)*ds),(int)((w.y+w.h)*ds)};
    in.nativeVis=IRect{in.inner.l-1,in.inner.t-in.nativeTitleH,in.inner.r+1,in.inner.b+1};
    in.active=w.active; in.resizable=w.resizable; in.hasClose=true; in.hasMinMax=w.minmax; in.minEn=w.minEn; in.maxEn=w.minmax; in.hasIcon=w.icon;
    in.title=w.title; in.icon=(void*)1; in.hover=w.hover; in.maximized=w.maxd;
    FrameOut o; eng->layout(in,o);
    // left: the software engine (its own tint, no blur backdrop)
    fill(ls,in.inner,premul(RGBA{0xfa,0xfa,0xfa,255}));
    Image fr; fr.alloc(CW,CH); Surface fs=surfaceOf(fr); eng->draw(fs,in,o); fill(fs,in.inner,0,true); blit(ls,fr,0,0);
    // right: the GPU description through the CPU reference of the shader
    GpuFrame g; if(!eng->gpuDescribe(in,o,g)) continue; // software-only engine (XP styles): the left half is the render
    Image decor; decor.alloc(std::max(g.decor.w(),1),std::max(g.decor.h(),1));
    { Surface ds2=surfaceOf(decor); ds2.clip=IRect{0,0,decor.w,decor.h};
      if(!g.iconBox.empty()) platDrawIcon(ds2,in.icon,IRect{g.iconBox.l-g.decor.l,g.iconBox.t-g.decor.t,g.iconBox.r-g.decor.l,g.iconBox.b-g.decor.t},255);
      if(!g.textBox.empty()){ FontSpec f; f.tiny=in.tool; Surface cs2=ds2.clipped(IRect{g.textClip.l-g.decor.l,0,g.textClip.r-g.decor.l,decor.h}); platDrawText(cs2,in.title,f,dpi,IRect{g.textBox.l-g.decor.l,g.textBox.t-g.decor.t,g.textBox.r-g.decor.l,g.textBox.b-g.decor.t},RGBA{0,0,0,255},false); } }
    GpuRefEnv e; e.atlas=eng->gpuAtlas(); e.decor=&decor; e.canvasW=CW; e.canvasH=CH;
    IRect holeR=in.inner; e.srcRect=IRect{0,0,holeR.w(),holeR.h()};
    e.content=[&](float tx,float ty,float* c){ bool grid=((int)tx%32==0)||((int)ty%32==0); float v=grid?0.85f:0.98f; c[0]=c[1]=c[2]=v; c[3]=1; };
    e.blur=[&](float x,float y,float* c){ int ix=std::clamp((int)x,0,CW-1), iy=std::clamp((int)y,0,CH-1); const float* p=&blurred[((size_t)iy*CW+ix)*3]; c[0]=p[0]; c[1]=p[1]; c[2]=p[2]; c[3]=1; };
    IRect R=isect(g.outer,IRect{0,0,CW,CH});
    for(int y=R.t;y<R.b;y++) for(int x=R.l;x<R.r;x++){
      float s[4]; gpuRefShade(g,e,x+0.5f,y+0.5f,s);
      float* d=&rc[((size_t)y*CW+x)*4]; gpuOver(d,s); }
    // bottom of the window shows the unblurred backdrop? no: the whole scene is redrawn per frame
  }
  Image r2; r2.alloc(CW,CH); for(size_t i=0;i<r2.px.size();i++){ auto q=[&](float c){return (uint32_t)std::lround(std::clamp(c,0.f,1.f)*255);}; r2.px[i]=0xff000000u|(q(rc[i*4])<<16)|(q(rc[i*4+1])<<8)|q(rc[i*4+2]); }
  Image both; both.alloc(CW*2+8,CH); Surface bs=surfaceOf(both); fill(bs,IRect{0,0,both.w,both.h},premul(RGBA{0,0,0,255}));
  blit(bs,left,0,0); blit(bs,r2,CW+8,0);
  savePng(outp.c_str(),both); return fail;
}
