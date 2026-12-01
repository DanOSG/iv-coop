#include <cstdlib>
#include <iostream>
#include "story/cutscene_policy.h"
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " #x "\n"; std::exit(1); } } while(false)
using namespace ivc::story::cutscene;
int main() {
  PlaybackWatch w;
  w.reset(0,8000,true); // old scene left a time/skip flag behind
  CHECK(w.sample(1001,true,true,8000,true)==Progress::Waiting);
  CHECK(!w.started); // neither finished nor loaded proves new playback
  CHECK(w.sample(2000,false,false,0,false)==Progress::Waiting);
  CHECK(!w.started); // loading activity is not a finished scene
  CHECK(w.sample(3000,false,true,20,false)==Progress::Waiting);
  CHECK(w.started);
  CHECK(w.sample(5000,true,true,2000,false)==Progress::Waiting);
  CHECK(w.sample(5199,true,true,2000,false)==Progress::Waiting);
  CHECK(w.sample(5200,true,true,2000,false)==Progress::Finished);
  w.reset(0,0,false);
  CHECK(w.sample(44999,true,true,0,false)==Progress::Waiting);
  CHECK(w.sample(45000,true,true,0,false)==Progress::LoadTimeout);
  w.reset(0,0,false);
  CHECK(w.sample(5000,false,false,123,false)==Progress::Waiting);
  CHECK(w.started && !w.ready);
  CHECK(w.sample(45000,false,false,456,false)==Progress::LoadTimeout); // advancing clock cannot hide stuck loading
  w.reset(0,0,false);
  CHECK(w.sample(1000,true,false,0,true)==Progress::Waiting);
  CHECK(w.sample(1200,true,false,0,true)==Progress::Finished); // real immediate skip, not stale skip
  w.reset(0,0,false);
  CHECK(w.sample(1,false,true,1,false)==Progress::Waiting);
  CHECK(w.sample(45001,true,false,1,false)==Progress::Stalled); // lost finish/load transition bounded too
  w.reset(0,0,false);
  CHECK(w.sample(1,false,true,1,false)==Progress::Waiting);
  CHECK(w.sample(30000,false,true,1,false,true)==Progress::Waiting); // pause must not count as a stall
  CHECK(w.sample(70000,false,true,1,false)==Progress::Waiting);
  CHECK(w.sample(75000,false,true,1,false)==Progress::Stalled);
  w.reset(0,0,false);
  CHECK(w.sample(600000,false,true,600000,false)==Progress::PlaybackTimeout);
  w.reset(0xFFFFFF00u,0,false);
  CHECK(w.sample(0x0000AFC8u,true,true,0,false)==Progress::LoadTimeout); // tick rollover, no sleeping
  std::cout << "DPatch 5: cutscene startup, stale flags, actual finish, skip, stall and timeout policy passed\n";
}
