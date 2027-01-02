#include "blur_rasterizer.hpp"
#include <chrono>
#include <iostream>
#include <vector>
int main() {
 std::vector<unsigned char> src(64*64*4,255);
 auto cursor=hcb::prepareCursor(src.data(),64,64,64,64);
 std::vector<hcb::RasterPoint> path;
 for(int i=0;i<192;i++) path.push_back({50.0+i*7.5,55.0,1.0/192});
 hcb::RasterWorkspace ws;
 for(double sigma:{0.3,2.0,16.0}) {
  auto start=std::chrono::steady_clock::now();
  auto bmp=hcb::rasterizeMotionBlur(cursor,1600,180,path,3.5,sigma,&ws);
  std::cout<<"sigma="<<sigma<<" ms="<<std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count()<<" alpha="<<(int)bmp.maxAlpha<<"\n";
 }
}
