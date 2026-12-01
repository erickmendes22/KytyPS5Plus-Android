#include "graphics/host_gpu/renderer/demonsCounterImagePolicy.h"
#include <cassert>
#include <iostream>
using namespace Libs::Graphics::DemonsCounterGate;
int main(){for(unsigned m=0;m<2048;++m){ImageFacts f{bool(m&1),bool(m&2),bool(m&4),bool(m&8),bool(m&16),bool(m&32),bool(m&64),bool(m&128),bool(m&256),bool(m&512),bool(m&1024)};bool ok=!f.requested_clear&&!f.requested_stencil&&f.selected&&!f.ambiguous_selection&&!f.alias_conversion&&f.current&&(!f.native_depth||(!f.storage&&f.depth_safe))&&(!f.storage||(f.unique_region&&f.storage_ready));assert((ImageRefusal(f)==nullptr)==ok);}ImageFacts f{};f.selected=f.current=true;assert(!ImageRefusal(f));f.native_depth=true;assert(ImageRefusal(f));f.depth_safe=true;assert(!ImageRefusal(f));f.storage=true;assert(ImageRefusal(f));std::cout<<"2048 image owner admissions passed\n";}
