#include <windows.h>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <shared_mutex>
#include <sstream>
#include <thread>
#include <atomic>
#include <chrono>
#include <vector>
#include <cstdio>
#include <cinttypes>
namespace fs=std::filesystem; using namespace std::chrono;
int bad=0; void ck(bool ok,const char*w){ if(!ok){bad++;} printf("%s %s\n",ok?"ok  ":"FAIL",w); }
struct D{ std::atomic<int>*p; ~D(){ if(p) ++*p; } };
int main(int argc,char**argv){
  ck(argc==3 && !strcmp(argv[2],"two words"),"arguments");
  { std::mutex m; std::condition_variable cv; long n=0; std::vector<std::thread> t; int q=0,got=0; bool end=false;
    for(int i=0;i<8;i++) t.emplace_back([&]{ for(int k=0;k<200000;k++){ std::lock_guard l(m); n++; } });
    for(auto&x:t)x.join(); ck(n==1600000,"mutex, 8 threads"); t.clear();
    for(int i=0;i<4;i++) t.emplace_back([&]{ std::unique_lock l(m); for(;;){ cv.wait(l,[&]{return q>0||end;}); if(q>0){q--;got++;} else return; } });
    for(int i=0;i<200000;i++){ { std::lock_guard l(m); q++; } if(i&1) cv.notify_one(); else cv.notify_all(); }
    { std::lock_guard l(m); end=true; } cv.notify_all(); for(auto&x:t)x.join(); ck(got==200000,"condition variable"); t.clear();
    std::atomic<int> to{0}, wk{0}; bool go=false; 
    for(int i=0;i<4;i++) t.emplace_back([&]{ for(int k=0;k<3000;k++){ std::unique_lock l(m); if(cv.wait_for(l,microseconds(300))==std::cv_status::timeout) to++; else wk++; } });
    std::atomic<bool> st{false}; std::thread w([&]{ while(!st){ cv.notify_one(); if(rand()%3==0) std::this_thread::sleep_for(microseconds(900)); } }); for(auto&x:t)x.join(); st=true; w.join(); (void)go;
    printf("     timeouts %d wakes %d\n",(int)to,(int)wk); ck(to+wk==12000,"timed waits against wakes"); t.clear();
    auto a=steady_clock::now(); { std::unique_lock l(m); cv.wait_for(l,milliseconds(120)); } auto d=duration<double>(steady_clock::now()-a).count(); ck(d>.1&&d<.25,"wait of 120 ms"); }
  { std::shared_mutex m; long n=0; std::atomic<int> rd{0}; std::atomic<bool> wrong{false}; std::vector<std::thread> t;
    for(int i=0;i<6;i++) t.emplace_back([&,i]{ for(int k=0;k<60000;k++) if(i<2){ std::unique_lock l(m); if(rd) wrong=true; n++; } else { std::shared_lock l(m); rd++; rd--; } });
    for(auto&x:t)x.join(); ck(n==120000&&!wrong,"shared lock"); }
  { std::atomic<int> gone{0}; std::thread([&]{ thread_local D d{&gone}; (void)&d; }).join(); ck(gone==1,"thread_local clean-up"); }
  { std::atomic<int> c{0}; std::vector<std::thread> t; for(int i=0;i<8;i++) t.emplace_back([&]{ for(int k=0;k<2000;k++) try{ throw std::runtime_error("x"); }catch(std::exception&){ c++; } }); for(auto&x:t)x.join(); ck(c==16000,"exceptions, 8 threads"); }
  { fs::path d=fs::u8path(argv[1])/fs::u8path("xp t\u00e9st \u65e5"); std::error_code ec; fs::remove_all(d,ec); ck(fs::create_directories(d/"a/b"),"folders");
    { std::ofstream o(d/"a/f.txt",std::ios::binary); o<<"hello "<<3.25<<' '<<12345678901LL<<' '<<std::hex<<255; }
    std::stringstream s; { std::ifstream i(d/"a/f.txt"); s<<i.rdbuf(); } ck(s.str()=="hello 3.25 12345678901 ff","streams");
    ck(fs::file_size(d/"a/f.txt")==s.str().size(),"file size"); ck(fs::copy_file(d/"a/f.txt",d/"a/g.txt",fs::copy_options::overwrite_existing),"copy");
    ck(fs::equivalent(d/"a/f.txt",d/"a/../a/f.txt")&&!fs::equivalent(d/"a/f.txt",d/"a/g.txt"),"same file");
    ck(fs::canonical(d/"a/../a/f.txt")==fs::absolute(d/"a/f.txt").make_preferred(),"canonical"); 
    if(FILE*f=fopen((d/"a/u.txt").u8string().c_str(),"wb")){ fputs("x",f); fclose(f);} ck(fs::exists(d/"a/u.txt"),"UTF-8 name in fopen");
    fs::rename(d/"a/u.txt",d/"a/v.txt",ec); ck(!ec&&fs::exists(d/"a/v.txt"),"rename"); auto t=fs::last_write_time(d/"a/v.txt"); fs::last_write_time(d/"a/v.txt",t-hours(5)); ck(abs(fs::last_write_time(d/"a/v.txt")-(t-hours(5)))<seconds(2),"times"); fs::resize_file(d/"a/v.txt",1000); ck(fs::file_size(d/"a/v.txt")==1000,"resize");
    int n=0; for(auto&e:fs::recursive_directory_iterator(d)){ (void)e; n++; } ck(n==5,"listing"); ck(fs::space(d).available>0,"free space");
    { FILE*f=_wfopen((d/"big").c_str(),L"w+b"); char b[4096]; for(int i=0;i<4096;i++) b[i]=(char)(i*7); for(int i=0;i<8;i++) fwrite(b,1,4096,f); _fseeki64(f,5000,SEEK_SET); bool ok=fgetc(f)==(unsigned char)(char)((5000%4096)*7); _fseeki64(f,-1,SEEK_END); ok&=_ftelli64(f)==32767; fgetc(f); _fseeki64(f,-100,SEEK_CUR); ok&=_ftelli64(f)==32668; ck(ok,"seeking"); fclose(f);}    
    ck(fs::remove(d/"a/g.txt"),"delete"); fs::remove_all(d,ec); ck(!ec&&!fs::exists(d),"delete a tree"); ck(!fs::exists(d/"no"),"missing file"); }
  { char b[64]; int r=snprintf(b,8,"%s","0123456789"); ck(r==10&&!strcmp(b,"0123456"),"snprintf"); snprintf(b,64,"%zu %lld %08x %.3f %5.1f|%-4d|%g",(size_t)7,-5LL,48879,3.14159,2.26,3,1e20); ck(!strcmp(b,"7 -5 0000beef 3.142   2.3|3   |1e+20"),b); int x=0; float f=0; ck(sscanf("12 3.5","%d %f",&x,&f)==2&&x==12&&f==3.5f,"sscanf"); ck(std::stod("2.5")==2.5&&strtof("1.25",0)==1.25f&&std::stoll("-99999999999")==-99999999999LL,"numbers"); time_t t=86400; tm m; gmtime_s(&m,&t); ck(m.tm_year==70&&m.tm_mday==2,"time"); strftime(b,64,"%Y",&m); ck(!strcmp(b,"1970"),"strftime"); }
  printf("%d failed\n",bad); return bad; }
