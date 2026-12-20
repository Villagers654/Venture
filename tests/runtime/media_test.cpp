#include <doctest/doctest.h>
#include "media/media.h"
#include "media/surface_pool.h"
#include "media/codec_surface.h"
#include "media/ffmpeg_api.h"
#include "common/paths.h"
#include "android/native_window.h"
#include "gfx/shared_image.h"
#include "audio/audio.h"
#include "hle/libc/vfs.h"
#include "android_test_support.h"
#include "audio_test_support.h"
#include "hle/opensles/abi.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <thread>
#include <future>
#include <mutex>
#include "../async_wait.h"

using namespace venture;
namespace {
class RegionFile final:public hle::libc::File {
 public:
  std::vector<std::byte> bytes;
  std::int64_t sequential=17;
  RegionFile() {
    std::ifstream input(VENTURE_MEDIA_FIXTURE,std::ios::binary);
    std::vector<char> tone((std::istreambuf_iterator<char>(input)),{});
    bytes.resize(tone.size()+67);
    std::memcpy(bytes.data()+31,tone.data(),tone.size());
  }
  std::int64_t pread(void* p,std::uint64_t size,std::int64_t off) override {
    if(off<0 || static_cast<std::uint64_t>(off)>bytes.size())return -1;
    auto n=std::min<std::uint64_t>(size,bytes.size()-off);
    std::memcpy(p,bytes.data()+off,n);return n;
  }
  int stat(hle::libc::Stat* info) override {*info={};info->size=bytes.size();info->mode=0100400;return 0;}
};
class MemoryFile final:public hle::libc::File {
 public:
  std::vector<std::uint8_t> bytes;
  explicit MemoryFile(std::vector<std::uint8_t> b):bytes(std::move(b)) {}
  std::int64_t pread(void* p,std::uint64_t size,std::int64_t off) override {
    if(off<0 || static_cast<std::uint64_t>(off)>bytes.size())return -1;
    auto n=std::min<std::uint64_t>(size,bytes.size()-off);
    std::memcpy(p,bytes.data()+off,n);return n;
  }
  int stat(hle::libc::Stat* info) override {*info={};info->size=bytes.size();info->mode=0100400;return 0;}
};
// A RIFF/WAVE file with a LIST chunk of odd size (padded) ahead of "fmt ".
// extensible writes WAVE_FORMAT_EXTENSIBLE with format as its subformat.
std::vector<std::uint8_t> wave(int format,int bits,int channels,int rate,const std::vector<std::uint8_t>& data,
                               bool extensible=false,std::uint32_t data_size=UINT32_MAX) {
  std::vector<std::uint8_t> out;
  auto u16=[&](std::uint32_t v){out.push_back(v&0xff);out.push_back((v>>8)&0xff);};
  auto u32=[&](std::uint32_t v){u16(v&0xffff);u16(v>>16);};
  auto tag=[&](const char* t){out.insert(out.end(),t,t+4);};
  tag("RIFF");u32(0);tag("WAVE");
  tag("LIST");u32(5);tag("INFO");out.push_back(0);out.push_back(0);
  tag("fmt ");u32(extensible?40:16);u16(extensible?0xfffe:format);u16(channels);u32(rate);
  u32(rate*channels*bits/8);u16(channels*bits/8);u16(bits);
  if(extensible){u16(22);u16(bits);u32(0);u16(format);u16(0);u32(0x00100000);u32(0xaa000080);u32(0x719b3800);}
  tag("data");u32(data_size==UINT32_MAX?static_cast<std::uint32_t>(data.size()):data_size);
  out.insert(out.end(),data.begin(),data.end());
  return out;
}
media::Input memory_input(std::vector<std::uint8_t> bytes) {
  return media::file_input(std::make_shared<MemoryFile>(std::move(bytes)),0,INT64_MAX);
}
std::vector<std::int16_t> pcm16(const media::Sample& sample) {
  std::vector<std::int16_t> out(sample.bytes.size()/2);
  std::memcpy(out.data(),sample.bytes.data(),out.size()*2);return out;
}
media::Input input(std::shared_ptr<RegionFile> file) {
  return media::file_input(file,31,file->bytes.size()-67);
}
std::int64_t call(const char* name,std::initializer_list<std::uint64_t> args={}) {
  return static_cast<std::int64_t>(test::android_call("libmediandk.so",name,args).x0);
}
void pump() {
  float output[480]{};
  audio::Backend::get().process(audio::Direction::output,output,nullptr,240);
  std::this_thread::sleep_for(std::chrono::milliseconds(6));
}
bool manual_audio_device() {
  static const bool configured=audio::Backend::get().use_null_device(false);
  return configured;
}
}
TEST_CASE("missing dynamic media libraries return unsupported without native calls") {
  auto library=std::make_shared<media::Library>(std::filesystem::absolute("missing-media-libraries"));
  CHECK_FALSE(library->available());
  auto file=std::make_shared<RegionFile>();
  media::Extractor extractor(library);
  CHECK(extractor.open(input(file))==media::unsupported);
  media::Decoder decoder(library);
  media::Track track;track.mime="audio/mp4a-latm";track.rate=48000;track.channels=2;
  CHECK(decoder.configure(track)==media::unsupported);
  CHECK(decoder.send(nullptr)==media::bad_state);
}
TEST_CASE("container duration rounding retains its last decoded sample") {
  media::Pcm pcm;pcm.rate=48000;pcm.channels=2;pcm.time_us=39978667;
  pcm.samples.assign(1024*2,0.125f);
  media::trim_pcm(pcm,0,40000000);
  CHECK(pcm.samples.size()==2048); // 1024 frames, not 1023 after microsecond rounding.
  pcm.time_us=40000000;media::trim_pcm(pcm,0,40000000);CHECK(pcm.samples.empty());
  pcm.time_us=-21333;pcm.samples.assign(2048*2,0.125f);
  media::trim_pcm(pcm,0,0);CHECK(pcm.samples.size()==2048); // Remove exactly 1024 priming frames.
}
TEST_CASE("MOV AAC uses bounded positioned HLE reads and decodes authored tone") {
  auto file=std::make_shared<RegionFile>();media::Extractor extractor;
  REQUIRE(extractor.open(input(file))==0);
  REQUIRE(extractor.tracks().size()==1);
  auto track=extractor.tracks()[0];CHECK(track.mime=="audio/mp4a-latm");
  CHECK(track.rate==48000);CHECK(track.channels==2);CHECK(track.duration_us==250000);
  REQUIRE_FALSE(track.config.empty());
  CHECK(extractor.source_hash()=="73bca38a087a9d2017d4e576d572bc0d21de3039269631234a382fe641884507");
  media::Decoder decoder;REQUIRE(decoder.configure(track)==0);
  REQUIRE(extractor.select(0)==0);
  std::size_t samples=0;float peak=0;
  do {
    REQUIRE(extractor.sample().track==0);
    CHECK((extractor.sample().flags&~1u)==0);
    REQUIRE(decoder.send(&extractor.sample())==0);
    media::Pcm pcm;
    for(int result;(result=decoder.receive(&pcm))==1;) {
      CHECK(pcm.rate==48000);CHECK(pcm.channels==2);samples+=pcm.samples.size();
      for(auto value:pcm.samples)peak=std::max(peak,std::abs(value));
    }
  } while(extractor.advance());
  CHECK(samples>=24000);CHECK(peak>0.05f);CHECK(peak<0.2f);
  CHECK(file->sequential==17);
  CHECK(extractor.sample().track==-1);CHECK(extractor.sample().flags==0);
  REQUIRE(extractor.seek(100000,0)==0);CHECK(extractor.sample().time_us<=100000);
  CHECK(extractor.select(7)==media::invalid);
  REQUIRE(extractor.select(0,false)==0);CHECK_FALSE(extractor.advance());
  media::Extractor bad;
  auto invalid=input(file);invalid.length=16;
  CHECK(bad.open(invalid)==media::unsupported);
  CHECK_FALSE(media::file_input(file,INT64_MAX,4).read_at);
}
TEST_CASE("NDK extractor flags and MediaCodec buffers carry AAC to caller owned PCM") {
  for(auto key:{"AAC_PROFILE","MAX_INPUT_SIZE","CSD_0","COLOR_TRANSFER","ENCODER_PADDING"})
    REQUIRE(test::android_has_symbol("libmediandk.so",std::string("AMEDIAFORMAT_KEY_")+key));
  auto file=std::make_shared<RegionFile>();auto fd=hle::libc::FdTable::get().insert(file);
  auto extractor=static_cast<GuestAddr>(call("AMediaExtractor_new"));REQUIRE(extractor);
  REQUIRE(call("AMediaExtractor_setDataSourceFd",{extractor,static_cast<std::uint64_t>(fd),31,file->bytes.size()-67})==0);
  REQUIRE(call("AMediaExtractor_getTrackCount",{extractor})==1);
  auto format=static_cast<GuestAddr>(call("AMediaExtractor_getTrackFormat",{extractor,0}));REQUIRE(format);
  const char* mime="audio/mp4a-latm";
  auto codec=static_cast<GuestAddr>(call("AMediaCodec_createDecoderByType",{h2g(mime)}));REQUIRE(codec);
  REQUIRE(call("AMediaCodec_configure",{codec,format,0,0,0})==0);
  REQUIRE(call("AMediaCodec_start",{codec})==0);
  REQUIRE(call("AMediaExtractor_selectTrack",{extractor,0})==0);
  struct Info {std::int32_t offset,size;std::int64_t time;std::uint32_t flags;} info{};
  std::size_t decoded=0;float peak=0;bool eos=false;
  auto drain=[&] {
    for(int count=0;count<8;++count) {
      auto index=call("AMediaCodec_dequeueOutputBuffer",{codec,h2g(&info),100000});
      if(index==-2)continue;if(index==-1)break;REQUIRE(index==0);
      std::uint64_t size=0;auto buffer=call("AMediaCodec_getOutputBuffer",{codec,0,h2g(&size)});
      // As on Android, the size is the buffer's capacity and an EOS output still has one.
      REQUIRE(buffer);REQUIRE(size>=static_cast<std::uint64_t>(info.size));
      if(info.size) {
        auto pcm=g2h<std::int16_t>(buffer);
        for(std::size_t i=0;i<std::size_t(info.size)/2;++i)peak=std::max(peak,std::abs(pcm[i]/32768.0f));
        decoded+=info.size;
      }
      eos|=(info.flags&4)!=0;
      REQUIRE(call("AMediaCodec_releaseOutputBuffer",{codec,0,0})==0);
    }
  };
  do {
    CHECK(call("AMediaExtractor_getSampleTrackIndex",{extractor})==0);
    CHECK(call("AMediaExtractor_getSampleFlags",{extractor})==1);
    REQUIRE(call("AMediaCodec_dequeueInputBuffer",{codec,100000})==0);
    std::uint64_t capacity=0;auto buffer=static_cast<GuestAddr>(call("AMediaCodec_getInputBuffer",{codec,0,h2g(&capacity)}));REQUIRE(buffer);
    auto size=call("AMediaExtractor_readSampleData",{extractor,buffer,capacity});REQUIRE(size>0);
    auto time=call("AMediaExtractor_getSampleTime",{extractor});
    CHECK(call("AMediaCodec_queueInputBuffer",{codec,0,UINT64_MAX,1,0,0})==media::invalid);
    REQUIRE(call("AMediaCodec_queueInputBuffer",{codec,0,0,static_cast<std::uint64_t>(size),static_cast<std::uint64_t>(time),0})==0);
    drain();
  } while(call("AMediaExtractor_advance",{extractor}));
  CHECK(call("AMediaExtractor_getSampleFlags",{extractor})==0);
  CHECK(call("AMediaExtractor_getSampleTrackIndex",{extractor})==-1);
  REQUIRE(call("AMediaCodec_dequeueInputBuffer",{codec,100000})==0);
  REQUIRE(call("AMediaCodec_queueInputBuffer",{codec,0,0,0,250000,4})==0);drain();
  CHECK(eos);CHECK(decoded>=48000);CHECK(peak>0.05f);
  CHECK(file->sequential==17);
  REQUIRE(call("AMediaCodec_flush",{codec})==0);
  REQUIRE(call("AMediaCodec_stop",{codec})==0);
  REQUIRE(call("AMediaCodec_delete",{codec})==0);
  CHECK(call("AMediaCodec_start",{codec})==-10003);
  REQUIRE(call("AMediaFormat_delete",{format})==0);
  REQUIRE(call("AMediaExtractor_delete",{extractor})==0);
  CHECK(call("AMediaExtractor_getSampleFlags",{extractor})==0);
  hle::libc::FdTable::get().close(fd);
}
TEST_CASE("WAVE sources extract as Android's 16-bit audio/raw tracks and pass through the raw decoder") {
  // 8-bit unsigned mono at 8 kHz: 1000 frames.
  std::vector<std::uint8_t> u8(1000);
  for(std::size_t i=0;i<u8.size();++i)u8[i]=static_cast<std::uint8_t>(i%4==0?0:i%4==1?128:i%4==2?255:192);
  media::Extractor extractor;
  REQUIRE(extractor.open(memory_input(wave(1,8,1,8000,u8)))==0);
  REQUIRE(extractor.tracks().size()==1);
  auto track=extractor.tracks()[0];
  CHECK(track.mime=="audio/raw");CHECK(track.rate==8000);CHECK(track.channels==1);CHECK(track.duration_us==125000);
  REQUIRE(extractor.select(0)==0);
  REQUIRE(extractor.sample().track==0);CHECK(extractor.sample().flags==1);CHECK(extractor.sample().time_us==0);
  auto first=pcm16(extractor.sample());
  REQUIRE(first.size()==1000);
  CHECK(first[0]==-32768);CHECK(first[1]==0);CHECK(first[2]==32512);CHECK(first[3]==16384);
  CHECK_FALSE(extractor.advance());CHECK(extractor.error()==0);CHECK(extractor.sample().track==-1);
  // Seeking lands on the frame at that time; every frame is a sync sample.
  REQUIRE(extractor.seek(62500,0)==0);
  CHECK(extractor.sample().time_us==62500);CHECK(pcm16(extractor.sample()).size()==500);

  // 24-bit stereo through WAVE_FORMAT_EXTENSIBLE, longer than one 32 KiB sample.
  std::vector<std::uint8_t> s24;
  for(int i=0;i<10000;++i)for(int c=0;c<2;++c) {
    std::int32_t v=c?-(i<<8):(i<<8);
    s24.push_back(0x7f);s24.push_back(static_cast<std::uint8_t>(v>>8));s24.push_back(static_cast<std::uint8_t>(v>>16));
  }
  REQUIRE(extractor.open(memory_input(wave(1,24,2,48000,s24,true)))==0);
  CHECK(extractor.tracks()[0].channels==2);CHECK(extractor.tracks()[0].rate==48000);
  REQUIRE(extractor.select(0)==0);
  std::vector<std::int16_t> all;std::int64_t expected_time=0;
  do {
    CHECK(extractor.sample().time_us==expected_time);
    auto part=pcm16(extractor.sample());CHECK(part.size()*2<=32768);
    all.insert(all.end(),part.begin(),part.end());
    expected_time=static_cast<std::int64_t>(all.size()/2)*1000000/48000;
  } while(extractor.advance());
  REQUIRE(all.size()==20000);
  CHECK(all[2*1234]==1234);CHECK(all[2*1234+1]==-1234);

  // 32-bit float, clamped; a data size larger than the file reads to its end.
  std::vector<float> floats{0.5f,-1.5f,1.0f,-0.25f};
  std::vector<std::uint8_t> f32(floats.size()*4);std::memcpy(f32.data(),floats.data(),f32.size());
  REQUIRE(extractor.open(memory_input(wave(3,32,1,44100,f32,false,0x7fffffff)))==0);
  REQUIRE(extractor.select(0)==0);
  auto converted=pcm16(extractor.sample());
  REQUIRE(converted.size()==4);
  CHECK(converted[0]==16384);CHECK(converted[1]==-32768);CHECK(converted[2]==32767);CHECK(converted[3]==-8192);

  // The raw decoder passes 16-bit PCM through with its time.
  media::Decoder decoder;
  media::Track raw;raw.mime="audio/raw";raw.rate=44100;raw.channels=1;
  REQUIRE(decoder.configure(raw)==0);
  REQUIRE(decoder.send(&extractor.sample())==0);
  media::Pcm pcm;
  REQUIRE(decoder.receive(&pcm)==1);
  CHECK(pcm.rate==44100);CHECK(pcm.channels==1);CHECK(pcm.time_us==0);
  REQUIRE(pcm.samples.size()==4);CHECK(pcm.samples[0]==0.5f);CHECK(pcm.samples[1]==-1.0f);
  CHECK(decoder.receive(&pcm)==0);
  REQUIRE(decoder.send(nullptr)==0);CHECK(decoder.receive(&pcm)==-1);
  decoder.flush();CHECK(decoder.receive(&pcm)==0);

  // Formats Android's WAVExtractor does not play as audio/raw are refused.
  CHECK(extractor.open(memory_input(wave(2,4,1,8000,u8)))==media::unsupported);
  CHECK(extractor.tracks().empty());
  CHECK(extractor.open(memory_input(wave(1,12,1,8000,u8)))==media::unsupported);
  auto truncated=wave(1,16,1,8000,u8);truncated.resize(40);
  CHECK(extractor.open(memory_input(truncated))==media::unsupported);

  // WAVE needs no FFmpeg component.
  auto missing=std::make_shared<media::Library>(std::filesystem::absolute("missing-media-libraries"));
  media::Extractor native(missing);
  REQUIRE(native.open(memory_input(wave(1,16,2,22050,std::vector<std::uint8_t>(400))))==0);
  CHECK(native.tracks()[0].mime=="audio/raw");
  media::Decoder native_decoder(missing);
  CHECK(native_decoder.configure(raw)==0);
}
TEST_CASE("Opening long media bounds identity reads and avoids remote tail requests") {
  if(std::getenv("VENTURE_AUDIO_CAPTURE_SOURCE_SHA256"))return; // Capture preserves the full source identity.
  auto bytes=wave(1,16,2,48000,std::vector<std::uint8_t>(2*1024*1024));
  auto open=[&](bool streamed) {
    auto input=memory_input(bytes);
    input.streamed=streamed;
    std::uint64_t read=0;
    bool tail=false;
    input.read_at=[&,reader=input.read_at](void* dst,std::uint64_t count,std::int64_t offset) {
      read+=count;
      if(offset>0 && std::uint64_t(offset)+count>bytes.size()-65536)tail=true;
      return reader(dst,count,offset);
    };
    media::Extractor extractor;
    REQUIRE(extractor.open(std::move(input))==0);
    CHECK(extractor.source_hash().size()==64);
    CHECK(tail==!streamed);
    CHECK(read<=(streamed?1:2)*65536u+4096u);
    return extractor.source_hash();
  };
  const auto local=open(false),remote=open(true);
  bytes.back()^=1;
  CHECK(open(false)!=local);
  CHECK(open(true)==remote);
  bytes[128]^=1;
  CHECK(open(true)!=remote);
}
TEST_CASE("Callback sources share bounded reads and seek without knowing the file size") {
  std::vector<std::uint8_t> pcm(3*1024*1024);
  for(std::size_t i=0;i<pcm.size();++i)pcm[i]=std::uint8_t(i*31+i/1024);
  const auto bytes=wave(1,16,2,48000,pcm);
  for(bool known:{false,true}) {
    CAPTURE(known);
    int reads=0;
    auto input=media::callback_input(known?std::int64_t(bytes.size()):-1,
      [&,read=memory_input(bytes).read_at](void* p,std::uint64_t size,std::int64_t pos) {
        ++reads;
        return read(p,size,pos);
      },true);
    auto other=input;
    CHECK(reads==0);
    media::Extractor extractor;
    REQUIRE(extractor.open(input)==0);
    if(!std::getenv("VENTURE_AUDIO_CAPTURE_SOURCE_SHA256"))CHECK(reads==1);
    REQUIRE(extractor.select(0)==0);
    std::size_t offset=0;
    do {
      const auto& data=extractor.sample().bytes;
      REQUIRE(offset+data.size()<=pcm.size());
      CHECK(!std::memcmp(data.data(),pcm.data()+offset,data.size()));
      offset+=data.size();
    }while(extractor.advance());
    CHECK(offset==pcm.size());
    if(!std::getenv("VENTURE_AUDIO_CAPTURE_SOURCE_SHA256"))CHECK(reads<=8);
    const auto before=reads;
    REQUIRE(extractor.seek(1000000,0)==0);
    CHECK(extractor.sample().time_us==1000000);
    std::array<std::uint8_t,65536> split{};
    REQUIRE(other.read_at(split.data(),split.size(),65533)==std::int64_t(split.size()));
    CHECK(!std::memcmp(split.data(),bytes.data()+65533,split.size()));
    CHECK(reads==before);
  }
}
TEST_CASE("A surround WAV preserves its extractor layout and plays in stereo") {
  constexpr int channels=6;
  std::vector<std::uint8_t> data(channels*2*4800);
  // One impulse per channel in standard 5.1 order.
  for(int c=0;c<channels;++c)data[(c*channels+c)*2+1]=64;
  auto input=memory_input(wave(1,16,channels,48000,data,true));
  media::Extractor extractor;
  REQUIRE(extractor.open(input)==0);
  REQUIRE(extractor.select(0)==0);
  const auto& track=extractor.tracks()[0];
  REQUIRE(track.channels==channels);
  media::Decoder decoder;
  REQUIRE(decoder.configure(track)==0);
  REQUIRE(decoder.send(&extractor.sample())==0);
  media::Pcm out;
  REQUIRE(decoder.receive(&out)==1);
  REQUIRE(out.channels==2);
  REQUIRE(out.samples.size()>=12);
  CHECK(out.samples[0]>0);CHECK(out.samples[1]==0);
  CHECK(out.samples[2]==0);CHECK(out.samples[3]==out.samples[0]);
  CHECK(out.samples[4]>0);CHECK(out.samples[5]==out.samples[4]);
  CHECK(out.samples[6]==0);CHECK(out.samples[7]==0);
  CHECK(out.samples[8]==out.samples[4]);CHECK(out.samples[9]==0);
  CHECK(out.samples[10]==0);CHECK(out.samples[11]==out.samples[4]);
  REQUIRE(manual_audio_device());
  media::Player player;
  REQUIRE(player.source(input)==0);
  REQUIRE(player.prepare()==0);
  REQUIRE(player.start()==0);
  for(int i=0;i<120 && !player.completed();++i)pump();
  CHECK(player.completed());
  player.release();
}

TEST_CASE("NDK extractor and the audio/raw MediaCodec decode a WAVE file descriptor") {
  // Audio360 opens .wav sounds this way: AMediaExtractor_setDataSourceFd, then
  // a decoder created from the track's mime.
  std::vector<std::uint8_t> data(2*2*3000);
  for(std::size_t i=0;i<data.size()/2;++i){auto v=static_cast<std::int16_t>(i*7-9000);std::memcpy(data.data()+i*2,&v,2);}
  auto file=std::make_shared<MemoryFile>(wave(1,16,2,48000,data));
  auto fd=hle::libc::FdTable::get().insert(file);
  auto extractor=static_cast<GuestAddr>(call("AMediaExtractor_new"));REQUIRE(extractor);
  REQUIRE(call("AMediaExtractor_setDataSourceFd",{extractor,static_cast<std::uint64_t>(fd),0,file->bytes.size()})==0);
  REQUIRE(call("AMediaExtractor_getTrackCount",{extractor})==1);
  auto format=static_cast<GuestAddr>(call("AMediaExtractor_getTrackFormat",{extractor,0}));REQUIRE(format);
  GuestAddr mime=0;
  REQUIRE(call("AMediaFormat_getString",{format,h2g("mime"),h2g(&mime)})==1);
  REQUIRE(mime);CHECK(std::string(g2h<const char>(mime))=="audio/raw");
  std::int32_t value=0;
  REQUIRE(call("AMediaFormat_getInt32",{format,h2g("pcm-encoding"),h2g(&value)})==1);CHECK(value==2);
  REQUIRE(call("AMediaFormat_getInt32",{format,h2g("sample-rate"),h2g(&value)})==1);CHECK(value==48000);
  REQUIRE(call("AMediaFormat_getInt32",{format,h2g("channel-count"),h2g(&value)})==1);CHECK(value==2);
  auto codec=static_cast<GuestAddr>(call("AMediaCodec_createDecoderByType",{mime}));REQUIRE(codec);
  REQUIRE(call("AMediaCodec_configure",{codec,format,0,0,0})==0);
  REQUIRE(call("AMediaCodec_start",{codec})==0);
  REQUIRE(call("AMediaExtractor_selectTrack",{extractor,0})==0);
  struct Info {std::int32_t offset,size;std::int64_t time;std::uint32_t flags;} info{};
  std::vector<std::uint8_t> decoded;bool eos=false;
  auto drain=[&] {
    for(int count=0;count<8;++count) {
      auto index=call("AMediaCodec_dequeueOutputBuffer",{codec,h2g(&info),100000});
      if(index==-2)continue;if(index==-1)break;REQUIRE(index>=0);
      std::uint64_t size=0;auto buffer=call("AMediaCodec_getOutputBuffer",{codec,static_cast<std::uint64_t>(index),h2g(&size)});
      REQUIRE(buffer);
      auto bytes=g2h<std::uint8_t>(static_cast<GuestAddr>(buffer))+info.offset;
      decoded.insert(decoded.end(),bytes,bytes+info.size);
      eos|=(info.flags&4)!=0;
      REQUIRE(call("AMediaCodec_releaseOutputBuffer",{codec,static_cast<std::uint64_t>(index),0})==0);
    }
  };
  do {
    auto index=call("AMediaCodec_dequeueInputBuffer",{codec,100000});REQUIRE(index>=0);
    std::uint64_t capacity=0;
    auto buffer=static_cast<GuestAddr>(call("AMediaCodec_getInputBuffer",{codec,static_cast<std::uint64_t>(index),h2g(&capacity)}));REQUIRE(buffer);
    auto size=call("AMediaExtractor_readSampleData",{extractor,buffer,capacity});REQUIRE(size>0);
    auto time=call("AMediaExtractor_getSampleTime",{extractor});
    REQUIRE(call("AMediaCodec_queueInputBuffer",{codec,static_cast<std::uint64_t>(index),0,static_cast<std::uint64_t>(size),static_cast<std::uint64_t>(time),0})==0);
    drain();
  } while(call("AMediaExtractor_advance",{extractor}));
  auto index=call("AMediaCodec_dequeueInputBuffer",{codec,100000});REQUIRE(index>=0);
  REQUIRE(call("AMediaCodec_queueInputBuffer",{codec,static_cast<std::uint64_t>(index),0,0,62500,4})==0);
  for(int i=0;i<16 && !eos;++i)drain();
  CHECK(eos);
  CHECK(decoded==data);
  REQUIRE(call("AMediaCodec_stop",{codec})==0);
  REQUIRE(call("AMediaCodec_delete",{codec})==0);
  REQUIRE(call("AMediaFormat_delete",{format})==0);
  REQUIRE(call("AMediaExtractor_delete",{extractor})==0);
  hle::libc::FdTable::get().close(fd);
}
std::vector<std::uint8_t> fixture_bytes(const char* path) {
  std::ifstream input(path,std::ios::binary);
  return {std::istreambuf_iterator<char>(input),{}};
}
TEST_CASE("Embedded cover art is not a playable video track") {
  auto path=std::string(VENTURE_FIXTURE_DIR)+"/tone-cover.mp3";
  media::Extractor extractor;
  REQUIRE(extractor.open(memory_input(fixture_bytes(path.c_str())))==0);
  REQUIRE(extractor.tracks().size()==1);
  CHECK(extractor.tracks()[0].mime=="audio/mpeg");
  REQUIRE(extractor.select(0)==0);
  CHECK(extractor.sample().track==0);
}
TEST_CASE("Broadcast timestamps use one movie clock before and after seek") {
  auto path=std::string(VENTURE_FIXTURE_DIR)+"/pattern-clock.ts";
  for(int index=0;index<2;++index) {
    CAPTURE(index);
    media::Extractor extractor;
    REQUIRE(extractor.open(memory_input(fixture_bytes(path.c_str())))==0);
    REQUIRE(extractor.tracks().size()==2);
    REQUIRE(extractor.select(index)==0);
    REQUIRE(extractor.sample().track==index);
    const auto first=extractor.sample().time_us;
    // Preserve one 48 kHz AAC packet of priming before the first video PTS.
    CHECK(std::abs(first-(index?0:21333))<=1);
    int count=0;
    do {++count;} while(extractor.advance());
    CHECK(count==(index?13:12));
    CHECK(extractor.error()==0);
    REQUIRE(extractor.seek(0,0)==0);
    CHECK(extractor.sample().time_us==first);
  }
}
TEST_CASE("Selecting both tracks before reading keeps the first packet of each") {
  const auto path=std::string(VENTURE_FIXTURE_DIR)+"/pattern-clock.ts";
  for(int first:{0,1}) {
    media::Extractor extractor;
    REQUIRE(extractor.open(memory_input(fixture_bytes(path.c_str())))==0);
    REQUIRE(extractor.select(first)==0);
    REQUIRE(extractor.select(1-first)==0);
    std::array<int,2> counts{};
    while(extractor.sample().track>=0) {
      auto index=extractor.sample().track;
      REQUIRE(index<2);
      ++counts[index];
      if(!extractor.advance())break;
    }
    CHECK(extractor.error()==0);
    CHECK(counts[0]==12);
    CHECK(counts[1]==13);
  }
}

TEST_CASE("An incomplete container can be closed and reopened for playback") {
  for(auto file:{"pattern-av.mp4","pattern-vp9.webm","pattern-av1.mp4","pattern-clock.ts","tone-flac.mkv"}) {
    const auto bytes=fixture_bytes((std::string(VENTURE_FIXTURE_DIR)+"/"+file).c_str());
    CAPTURE(file);
    REQUIRE(bytes.size()>32);
    media::Extractor extractor;
    for(auto size:{std::size_t(32),bytes.size()/2,bytes.size()-1}) {
      CAPTURE(size);
      int status=extractor.open(memory_input({bytes.begin(),bytes.begin()+size}));
      if(status) {
        CHECK(status==media::unsupported);
        CHECK(extractor.tracks().empty());
        continue;
      }
      REQUIRE_FALSE(extractor.tracks().empty());
      REQUIRE(extractor.select(0)==0);
      int count=0;
      while(extractor.sample().track>=0) {
        REQUIRE(++count<=128);
        if(!extractor.advance())break;
      }
      CHECK((extractor.error()==0 || extractor.error()==media::unsupported));
    }
    REQUIRE(extractor.open(memory_input(bytes))==0);
    REQUIRE(extractor.select(0)==0);
    CHECK(extractor.sample().track==0);
    CHECK(extractor.error()==0);
  }
}
TEST_CASE("MP3 sources extract as audio/mpeg and decode the authored tone") {
  media::Extractor extractor;
  REQUIRE(extractor.open(memory_input(fixture_bytes(VENTURE_MP3_FIXTURE)))==0);
  REQUIRE(extractor.tracks().size()==1);
  auto track=extractor.tracks()[0];
  CHECK(track.mime=="audio/mpeg");CHECK(track.rate==44100);CHECK(track.channels==1);
  CHECK(track.duration_us>=240000);CHECK(track.duration_us<=300000);
  media::Decoder decoder;REQUIRE(decoder.configure(track)==0);
  REQUIRE(extractor.select(0)==0);
  std::size_t samples=0;float peak=0;
  do {
    REQUIRE(extractor.sample().track==0);
    REQUIRE(decoder.send(&extractor.sample())==0);
    media::Pcm pcm;
    while(decoder.receive(&pcm)==1) {
      CHECK(pcm.rate==44100);CHECK(pcm.channels==1);samples+=pcm.samples.size();
      for(auto value:pcm.samples)peak=std::max(peak,std::abs(value));
    }
  } while(extractor.advance());
  REQUIRE(decoder.send(nullptr)>=0);
  for(media::Pcm pcm;decoder.receive(&pcm)==1;)samples+=pcm.samples.size();
  CHECK(samples>=10000);CHECK(samples<=13000);CHECK(peak>0.09f);CHECK(peak<0.2f);  // lavfi sine peaks at 1/8
  REQUIRE(extractor.seek(100000,0)==0);CHECK(extractor.sample().time_us<=100000);
}
namespace {
// Decodes a fixture's only track; returns the stereo-or-mono output sample count and peak.
std::pair<std::size_t,float> decode_tone(const char* name,const char* mime,int rate,int channels) {
  media::Extractor extractor;
  REQUIRE(extractor.open(memory_input(fixture_bytes((std::string(VENTURE_FIXTURE_DIR)+"/"+name).c_str())))==0);
  REQUIRE(extractor.tracks().size()==1);
  auto track=extractor.tracks()[0];
  CHECK(track.mime==mime);CHECK(track.rate==rate);CHECK(track.channels==channels);
  media::Decoder decoder;REQUIRE(decoder.configure(track)==0);
  REQUIRE(extractor.select(0)==0);
  std::size_t samples=0;float peak=0;
  auto take=[&](media::Pcm& pcm) {
    CHECK(pcm.rate==rate);CHECK(pcm.channels==std::min(channels,2));samples+=pcm.samples.size()/pcm.channels;
    for(auto value:pcm.samples)peak=std::max(peak,std::abs(value));
  };
  do {
    REQUIRE(decoder.send(&extractor.sample())==0);
    for(media::Pcm pcm;decoder.receive(&pcm)==1;)take(pcm);
  } while(extractor.advance());
  REQUIRE(decoder.send(nullptr)>=0);
  for(media::Pcm pcm;decoder.receive(&pcm)==1;)take(pcm);
  return {samples,peak};
}
}
TEST_CASE("A two-frame DTS source is recognized without a filename") {
  auto [frames,peak]=decode_tone("tone-short.dts","audio/vnd.dts",48000,2);
  CHECK(frames==1024);
  CHECK(peak>0.05f);
  CHECK(peak<0.2f);
}
TEST_CASE("Opus, AC-3, surround E-AC-3 and FLAC extract with Android's types and decode the authored tone") {
  // 0.25 s of a 1 kHz sine at 1/8 full scale, 48 kHz (fixtures/media/README.md).
  for(auto [name,mime,channels]:{std::tuple{"tone-opus.webm","audio/opus",2},std::tuple{"tone-ac3.mp4","audio/ac3",2},
                                 std::tuple{"tone-eac3-51.mkv","audio/eac3",6},std::tuple{"tone-flac.mkv","audio/flac",2}}) {
    CAPTURE(name);
    auto [frames,peak]=decode_tone(name,mime,48000,channels);
    CHECK(frames>=11000);CHECK(frames<=16000);
    // The 5.1 tone has the sine on every channel; the stereo fold-down keeps it
    // near 1/8 (AC-3 coding loses up to about 3 dB of this tone).
    CHECK(peak>0.07f);CHECK(peak<0.2f);
  }
}
TEST_CASE("Interlaced H.264 decodes both fields to RGBA and NV12") {
  const auto path=std::string(VENTURE_FIXTURE_DIR)+"/pattern-fields.mp4";
  for(bool nv12:{false,true}) {
    CAPTURE(nv12);
    media::Extractor extractor;
    REQUIRE(extractor.open(memory_input(fixture_bytes(path.c_str())))==0);
    REQUIRE(extractor.tracks().size()==1);
    REQUIRE(extractor.select(0)==0);
    media::Decoder decoder;
    REQUIRE(decoder.configure(extractor.tracks()[0])==0);
    int count=0;
    bool draining=false;
    std::int64_t previous=-1;
    for(;;) {
      media::VideoFrame frame;
      auto result=decoder.receive(&frame,INT64_MIN,0,0,nv12);
      if(result==-1)break;
      REQUIRE(result>=0);
      if(result==1) {
        REQUIRE(++count<=6);
        CHECK(frame.width==160);
        CHECK(frame.height==96);
        CHECK(frame.time_us>previous);
        previous=frame.time_us;
        CHECK(frame.rgba.size()==(nv12?160*96*3/2:160*96*4));
      } else if(extractor.sample().track>=0) {
        REQUIRE(decoder.send(&extractor.sample())==0);
        extractor.advance();
      } else {
        REQUIRE_FALSE(draining);
        REQUIRE(decoder.send(nullptr)==0);
        draining=true;
      }
    }
    CHECK(draining);
    CHECK(count==6);
  }
}
TEST_CASE("AV1 extracts as video/av01 and decodes with or without a video engine") {
  media::Extractor extractor;REQUIRE(extractor.open(memory_input(fixture_bytes((std::string(VENTURE_FIXTURE_DIR)+"/pattern-av1.mp4").c_str())))==0);
  REQUIRE(extractor.tracks().size()==1);auto track=extractor.tracks()[0];
  CHECK(track.mime=="video/av01");CHECK(track.width==256);CHECK(track.height==144);
  REQUIRE(extractor.select(0)==0);media::Decoder decoder;
  REQUIRE(decoder.configure(track)==0);
  int frames=0;bool draining=false,eos=false;
  for(int budget=0;budget<200;++budget) {
    media::VideoFrame frame;auto result=decoder.receive(&frame);
    if(result==-1){eos=true;break;}REQUIRE(result>=0);
    if(result==1){CHECK(frame.rgba.size()==256*144*4);++frames;}
    else if(extractor.sample().track>=0) {
      const auto sent=decoder.send(&extractor.sample());
      REQUIRE(sent==0);extractor.advance();
    }
    else {REQUIRE_FALSE(draining);REQUIRE(decoder.send(nullptr)==0);draining=true;}
  }
  CHECK(frames==12);CHECK(eos);
}
TEST_CASE("NDK extractor and an audio/mpeg MediaCodec decode an MP3 file descriptor") {
  auto file=std::make_shared<MemoryFile>(fixture_bytes(VENTURE_MP3_FIXTURE));
  auto fd=hle::libc::FdTable::get().insert(file);
  auto extractor=static_cast<GuestAddr>(call("AMediaExtractor_new"));REQUIRE(extractor);
  REQUIRE(call("AMediaExtractor_setDataSourceFd",{extractor,static_cast<std::uint64_t>(fd),0,file->bytes.size()})==0);
  REQUIRE(call("AMediaExtractor_getTrackCount",{extractor})==1);
  auto format=static_cast<GuestAddr>(call("AMediaExtractor_getTrackFormat",{extractor,0}));REQUIRE(format);
  GuestAddr mime=0;
  REQUIRE(call("AMediaFormat_getString",{format,h2g("mime"),h2g(&mime)})==1);
  REQUIRE(mime);CHECK(std::string(g2h<const char>(mime))=="audio/mpeg");
  auto codec=static_cast<GuestAddr>(call("AMediaCodec_createDecoderByType",{mime}));REQUIRE(codec);
  REQUIRE(call("AMediaCodec_configure",{codec,format,0,0,0})==0);
  REQUIRE(call("AMediaCodec_start",{codec})==0);
  REQUIRE(call("AMediaExtractor_selectTrack",{extractor,0})==0);
  struct Info {std::int32_t offset,size;std::int64_t time;std::uint32_t flags;} info{};
  std::size_t decoded=0;float peak=0;bool eos=false;
  auto drain=[&] {
    for(int count=0;count<8;++count) {
      auto index=call("AMediaCodec_dequeueOutputBuffer",{codec,h2g(&info),100000});
      if(index==-2)continue;if(index==-1)break;REQUIRE(index>=0);
      std::uint64_t size=0;auto buffer=call("AMediaCodec_getOutputBuffer",{codec,static_cast<std::uint64_t>(index),h2g(&size)});
      REQUIRE(buffer);
      auto pcm=reinterpret_cast<const std::int16_t*>(g2h<std::uint8_t>(static_cast<GuestAddr>(buffer))+info.offset);
      for(std::size_t i=0;i<std::size_t(info.size)/2;++i)peak=std::max(peak,std::abs(pcm[i]/32768.0f));
      decoded+=info.size;eos|=(info.flags&4)!=0;
      REQUIRE(call("AMediaCodec_releaseOutputBuffer",{codec,static_cast<std::uint64_t>(index),0})==0);
    }
  };
  do {
    auto index=call("AMediaCodec_dequeueInputBuffer",{codec,100000});REQUIRE(index>=0);
    std::uint64_t capacity=0;
    auto buffer=static_cast<GuestAddr>(call("AMediaCodec_getInputBuffer",{codec,static_cast<std::uint64_t>(index),h2g(&capacity)}));REQUIRE(buffer);
    auto size=call("AMediaExtractor_readSampleData",{extractor,buffer,capacity});REQUIRE(size>0);
    auto time=call("AMediaExtractor_getSampleTime",{extractor});
    REQUIRE(call("AMediaCodec_queueInputBuffer",{codec,static_cast<std::uint64_t>(index),0,static_cast<std::uint64_t>(size),static_cast<std::uint64_t>(time),0})==0);
    drain();
  } while(call("AMediaExtractor_advance",{extractor}));
  auto index=call("AMediaCodec_dequeueInputBuffer",{codec,100000});REQUIRE(index>=0);
  REQUIRE(call("AMediaCodec_queueInputBuffer",{codec,static_cast<std::uint64_t>(index),0,0,250000,4})==0);
  for(int i=0;i<16 && !eos;++i)drain();
  CHECK(eos);CHECK(decoded>=20000);CHECK(peak>0.09f);CHECK(peak<0.2f);
  REQUIRE(call("AMediaCodec_stop",{codec})==0);
  REQUIRE(call("AMediaCodec_delete",{codec})==0);
  REQUIRE(call("AMediaFormat_delete",{format})==0);
  REQUIRE(call("AMediaExtractor_delete",{extractor})==0);
  hle::libc::FdTable::get().close(fd);
}
TEST_CASE("NDK extractor reads an AMediaDataSource through its guest callbacks") {
  // Unity's AndroidVideoMedia reads clips inside asset bundles through
  // AMediaExtractor_setDataSourceCustom (Batman: Arkham Shadow cutscenes).
  std::ifstream fixture(VENTURE_MEDIA_FIXTURE,std::ios::binary);
  std::vector<char> bytes((std::istreambuf_iterator<char>(fixture)),{});REQUIRE(bytes.size()>1000);
  struct Source {std::vector<char>* bytes;std::int64_t size;} known{&bytes,std::int64_t(bytes.size())},unknown{&bytes,-1};
  std::atomic<int> reads{0},closes{0};std::atomic<std::uint64_t> largest{0};std::atomic<GuestAddr> closed{0};
  auto read_at=test::android_callback([&](const GuestCallArgs& a){
    auto& s=*g2h<Source>(a.integers[0]);auto off=std::int64_t(a.integers[1]);auto size=a.integers[3];
    ++reads;largest=std::max<std::uint64_t>(largest,size);
    if(off<0 || off>std::int64_t(s.bytes->size()))return GuestCallResult{std::uint64_t(-1)};
    auto n=std::min<std::uint64_t>(size,s.bytes->size()-off);
    n=std::min<std::uint64_t>(n,4093);  // short reads are legal
    std::memcpy(g2h(a.integers[2]),s.bytes->data()+off,n);return GuestCallResult{n};});
  auto get_size=test::android_callback([](const GuestCallArgs& a){return GuestCallResult{std::uint64_t(g2h<Source>(a.integers[0])->size)};});
  auto close=test::android_callback([&](const GuestCallArgs& a){++closes;closed=a.integers[0];return GuestCallResult{};});
  auto open=[&](Source& s,bool with_read=true) {
    auto source=static_cast<GuestAddr>(call("AMediaDataSource_new"));REQUIRE(source);
    call("AMediaDataSource_setUserdata",{source,h2g(&s)});
    if(with_read)call("AMediaDataSource_setReadAt",{source,read_at});
    call("AMediaDataSource_setGetSize",{source,get_size});
    call("AMediaDataSource_setClose",{source,close});
    auto extractor=static_cast<GuestAddr>(call("AMediaExtractor_new"));REQUIRE(extractor);
    auto status=call("AMediaExtractor_setDataSourceCustom",{extractor,source});
    call("AMediaDataSource_delete",{source});  // the extractor keeps its own copy of the callbacks
    return std::pair{extractor,status};
  };
  for(auto* s:{&known,&unknown}) {
    reads=0;closes=0;largest=0;
    auto [extractor,status]=open(*s);REQUIRE(status==0);
    CHECK(reads>0);CHECK(largest<=65536);CHECK(closes==0);
    REQUIRE(call("AMediaExtractor_getTrackCount",{extractor})==1);
    REQUIRE(call("AMediaExtractor_selectTrack",{extractor,0})==0);
    std::vector<std::byte> sample(65536);int samples=0;
    do {
      REQUIRE(call("AMediaExtractor_readSampleData",{extractor,h2g(sample.data()),sample.size()})>0);++samples;
    } while(call("AMediaExtractor_advance",{extractor}));
    CHECK(samples>=10);
    REQUIRE(call("AMediaExtractor_seekTo",{extractor,100000,0})==0);
    CHECK(call("AMediaExtractor_getSampleTime",{extractor})<=100000);
    REQUIRE(call("AMediaExtractor_delete",{extractor})==0);
    CHECK(closes==1);CHECK(closed==h2g(s));  // released with the extractor, as AOSP NuMediaExtractor
  }
  {
    // Unity's AndroidVideoMedia flow on an H.264 + AAC clip read only through the
    // callbacks (Syberia VR's cinema cutscene): both tracks, interleaved samples,
    // and the AAC track decoded by AMediaCodec into PCM.
    std::ifstream av_file(VENTURE_AV_FIXTURE,std::ios::binary);
    std::vector<char> av((std::istreambuf_iterator<char>(av_file)),{});REQUIRE(av.size()>1000);
    Source clip{&av,std::int64_t(av.size())};reads=0;closes=0;
    auto [extractor,status]=open(clip);REQUIRE(status==0);CHECK(reads>0);
    REQUIRE(call("AMediaExtractor_getTrackCount",{extractor})==2);
    std::string mimes[2];GuestAddr formats[2]{};
    for(int t=0;t<2;++t) {
      formats[t]=static_cast<GuestAddr>(call("AMediaExtractor_getTrackFormat",{extractor,std::uint64_t(t)}));REQUIRE(formats[t]);
      const char* mime=nullptr;const char* key="mime";
      REQUIRE(call("AMediaFormat_getString",{formats[t],h2g(key),h2g(&mime)})==1);mimes[t]=mime;
      REQUIRE(call("AMediaExtractor_selectTrack",{extractor,std::uint64_t(t)})==0);
    }
    CHECK(mimes[0]=="video/avc");CHECK(mimes[1]=="audio/mp4a-latm");
    const char* aac="audio/mp4a-latm";
    auto codec=static_cast<GuestAddr>(call("AMediaCodec_createDecoderByType",{h2g(aac)}));REQUIRE(codec);
    REQUIRE(call("AMediaCodec_configure",{codec,formats[1],0,0,0})==0);REQUIRE(call("AMediaCodec_start",{codec})==0);
    struct Info {std::int32_t offset,size;std::int64_t time;std::uint32_t flags;} info{};
    std::size_t decoded=0;int per_track[2]{};
    auto drain=[&] {
      for(int count=0;count<8;++count) {
        auto index=call("AMediaCodec_dequeueOutputBuffer",{codec,h2g(&info),20000});
        if(index==-2)continue;if(index<0)break;
        decoded+=info.size;REQUIRE(call("AMediaCodec_releaseOutputBuffer",{codec,std::uint64_t(index),0})==0);
      }
    };
    do {
      auto track=call("AMediaExtractor_getSampleTrackIndex",{extractor});REQUIRE((track==0 || track==1));++per_track[track];
      if(track!=1)continue;
      auto index=call("AMediaCodec_dequeueInputBuffer",{codec,100000});REQUIRE(index>=0);
      std::uint64_t capacity=0;auto buffer=call("AMediaCodec_getInputBuffer",{codec,std::uint64_t(index),h2g(&capacity)});REQUIRE(buffer);
      auto size=call("AMediaExtractor_readSampleData",{extractor,std::uint64_t(buffer),capacity});REQUIRE(size>0);
      auto time=call("AMediaExtractor_getSampleTime",{extractor});
      REQUIRE(call("AMediaCodec_queueInputBuffer",{codec,std::uint64_t(index),0,std::uint64_t(size),std::uint64_t(time),0})==0);
      drain();
    } while(call("AMediaExtractor_advance",{extractor}));
    drain();
    CHECK(per_track[0]>=10);CHECK(per_track[1]>=10);CHECK(decoded>0);
    REQUIRE(call("AMediaCodec_delete",{codec})==0);
    for(auto f:formats)call("AMediaFormat_delete",{f});
    REQUIRE(call("AMediaExtractor_delete",{extractor})==0);CHECK(closes==1);
  }
  // No readAt is an invalid parameter; a source that fails to open stays the caller's to close.
  closes=0;auto [no_read,status]=open(known,false);CHECK(status==media::invalid);
  call("AMediaExtractor_delete",{no_read});
  std::vector<char> junk(4096,'x');Source bad{&junk,4096};
  auto [rejected,rejected_status]=open(bad);CHECK(rejected_status==media::unsupported);
  call("AMediaExtractor_delete",{rejected});CHECK(closes==0);
  auto extractor=static_cast<GuestAddr>(call("AMediaExtractor_new"));
  CHECK(call("AMediaExtractor_setDataSourceCustom",{extractor,0})==media::invalid);
  call("AMediaExtractor_delete",{extractor});
  for(auto cb:{read_at,get_size,close})test::android_remove_callback(cb);
}
TEST_CASE("audio player prepares seeks loops drains PCM and releases bounded worker") {
  REQUIRE(manual_audio_device());
  auto file=std::make_shared<RegionFile>();media::Player player;
  REQUIRE(player.source(input(file))==0);REQUIRE(player.prepare()==0);
  auto stream=player.stream();REQUIRE(stream);
  // The null device has no autonomous consumer. Advance it only when owned
  // PCM is ready; host worker scheduling is not the clock of this test.
  std::vector<float> queued, delivered;
  auto pull_ready=[&](std::uint32_t limit=240, bool capture=false) {
    const auto deadline=std::chrono::steady_clock::now()+venture::test::hang_timeout;
    for (;;) {
      REQUIRE(player.error()==0);
      if(player.completed())return false;
      const auto available=stream->ring.readable();
      const bool eos=stream->source_eos.load(std::memory_order_acquire);
      if(available>=240 || (eos && available)) {
        std::uint32_t contiguous=0;
        const auto* input=stream->ring.read_pointer(&contiguous);
        const auto frames=std::min({available,limit,contiguous});
        REQUIRE(frames>0);
        if(capture)queued.insert(queued.end(),input,input+frames*2);
        float output[480]{};
        audio::Backend::get().process(audio::Direction::output,output,nullptr,frames);
        if(capture)delivered.insert(delivered.end(),output,output+frames*2);
        return true;
      }
      REQUIRE(std::chrono::steady_clock::now()<deadline);
      std::this_thread::yield();
    }
  };
  CHECK(player.duration_us()==250000);player.loop(true);REQUIRE(player.start()==0);
  const auto loop_origin=stream->frames_read.load();
  while(stream->frames_read.load()-loop_origin<18000)
    REQUIRE(pull_ready(std::min<std::int64_t>(240,18000-(stream->frames_read.load()-loop_origin))));
  CHECK(stream->frames_read.load()-loop_origin==18000); // 375 ms crosses a loop.
  CHECK(player.playing());CHECK_FALSE(player.completed());
  REQUIRE(player.pause()==0);auto position=player.position_us();
  float paused[480]{};
  audio::Backend::get().process(audio::Direction::output,paused,nullptr,240);
  CHECK(player.position_us()==position);
  CHECK(std::all_of(std::begin(paused),std::end(paused),[](float value){return value==0;}));
  REQUIRE(player.seek(70000)==0);CHECK(player.position_us()==70000);

  // Snapshot each contiguous queued segment before consuming it. The manual
  // consumer owns the read side, so the producer cannot overwrite these samples.
  // Compare delivery sample-for-sample, including the short final segment, without
  // using a separately initialized AAC decoder as an oracle for decoder history.
  const auto seek_origin=stream->frames_read.load();
  player.loop(false);REQUIRE(player.start()==0);
  while(pull_ready(240,true)) {}
  CHECK(player.completed());CHECK_FALSE(player.playing());
  CHECK(player.position_us()==250000);
  CHECK(stream->frames_read.load()-seek_origin==8640);
  REQUIRE(queued.size()==8640*2);
  REQUIRE(delivered.size()==queued.size());
  CHECK(std::equal(delivered.begin(),delivered.end(),queued.begin()));
  CHECK(stream->non_silent_written>0);
  CHECK(stream->xruns==0);CHECK(stream->missing_frames==0);
  player.release();player.release();CHECK_FALSE(player.playing());
  CHECK(player.start()==media::bad_state);
}
TEST_CASE("NDK missing libraries returns logged unsupported" * doctest::skip()) {
  REQUIRE_FALSE(media::Library::get()->available());
  CHECK(call("AMediaCodec_createDecoderByType",{h2g("audio/mp4a-latm")})==0);
  auto file=std::make_shared<RegionFile>();auto fd=hle::libc::FdTable::get().insert(file);
  auto extractor=static_cast<GuestAddr>(call("AMediaExtractor_new"));REQUIRE(extractor);
  CHECK(call("AMediaExtractor_setDataSourceFd",{extractor,static_cast<std::uint64_t>(fd),31,file->bytes.size()-67})==media::unsupported);
  CHECK(call("AMediaExtractor_getTrackCount",{extractor})==0);
  CHECK(call("AMediaExtractor_delete",{extractor})==0);
  hle::libc::FdTable::get().close(fd);
}
TEST_CASE("OpenSL file descriptor and URI players use decoded PCM seek and loop") {
  namespace sl=hle::opensles::abi;
  audio::register_libraries();
  REQUIRE(manual_audio_device());
  auto invoke=[](GuestAddr fn,std::initializer_list<std::uint64_t> args) {
    return test::audio_core::call(fn,args);
  };
  auto object=[](GuestAddr p)->const sl::ObjectTable& {return *g2h<sl::ObjectTable>(*g2h<GuestAddr>(p));};
  auto interface=[&](GuestAddr p,const char* name) {
    auto id=*g2h<GuestAddr>(test::audio_core::symbol("libOpenSLES.so",name));
    GuestAddr result=0;REQUIRE(invoke(object(p).GetInterface,{p,id,h2g(&result)})==0);return result;
  };
  GuestAddr engine=0,mix=0;
  REQUIRE(invoke(test::audio_core::symbol("libOpenSLES.so","slCreateEngine"),{h2g(&engine),0,0,0,0,0})==0);
  REQUIRE(invoke(object(engine).Realize,{engine,0})==0);
  auto ei=interface(engine,"SL_IID_ENGINE");auto& et=*g2h<sl::EngineTable>(*g2h<GuestAddr>(ei));
  REQUIRE(invoke(et.CreateOutputMix,{ei,h2g(&mix),0,0,0})==0);
  REQUIRE(invoke(object(mix).Realize,{mix,0})==0);
  sl::OutputMixLocator output{4,0,mix};sl::Data sink{h2g(&output),0};
  std::uint32_t mime=1;
  auto file=std::make_shared<RegionFile>();auto fd=hle::libc::FdTable::get().insert(file);
  sl::FdLocator locator{0x800007bc,fd,31,static_cast<std::int64_t>(file->bytes.size()-67)};
  sl::Data source{h2g(&locator),h2g(&mime)};GuestAddr player=0;
  REQUIRE(invoke(et.CreateAudioPlayer,{ei,h2g(&player),h2g(&source),h2g(&sink),0,0,0})==0);
  REQUIRE(invoke(object(player).Realize,{player,0})==0);
  auto play=interface(player,"SL_IID_PLAY"),seek=interface(player,"SL_IID_SEEK");
  auto& pt=*g2h<sl::PlayTable>(*g2h<GuestAddr>(play));auto& st=*g2h<sl::SeekTable>(*g2h<GuestAddr>(seek));
  std::uint32_t duration=0;REQUIRE(invoke(pt.GetDuration,{play,h2g(&duration)})==0);CHECK(duration==250);
  REQUIRE(invoke(st.SetLoop,{seek,1,0,UINT32_MAX})==0);
  REQUIRE(invoke(pt.SetPlayState,{play,3})==0);
  for(int i=0;i<65;++i)pump();
  std::uint32_t state=0;REQUIRE(invoke(pt.GetPlayState,{play,h2g(&state)})==0);CHECK(state==3);
  REQUIRE(invoke(st.SetPosition,{seek,80,2})==0);
  REQUIRE(invoke(st.SetLoop,{seek,0,0,UINT32_MAX})==0);
  for(int i=0;i<65;++i)pump();
  REQUIRE(invoke(pt.GetPlayState,{play,h2g(&state)})==0);CHECK(state==1);
  CHECK(file->sequential==17);invoke(object(player).Destroy,{player});hle::libc::FdTable::get().close(fd);
  // Mount only this authored fixture as the test's APK alias. URI resolution
  // still goes through the actual HLE VFS, never FFmpeg's file protocol.
  auto& config=process_config();auto previous_apk=config.apk;auto previous_package=config.package;
  config.package="com.venture.media.test";config.apk=VENTURE_MEDIA_FIXTURE;
  auto uri="file://"+config.guest_apk_path();sl::UriLocator url{1,0,h2g(uri.c_str())};
  source={h2g(&url),h2g(&mime)};player=0;
  REQUIRE(invoke(et.CreateAudioPlayer,{ei,h2g(&player),h2g(&source),h2g(&sink),0,0,0})==0);
  REQUIRE(invoke(object(player).Realize,{player,0})==0);
  play=interface(player,"SL_IID_PLAY");auto& up=*g2h<sl::PlayTable>(*g2h<GuestAddr>(play));
  REQUIRE(invoke(up.SetPlayState,{play,3})==0);
  for(int i=0;i<65;++i)pump();
  REQUIRE(invoke(up.GetPlayState,{play,h2g(&state)})==0);CHECK(state==1);
  CHECK(audio::Backend::get().mixer_stats().non_silent_samples>0);
  invoke(object(engine).Destroy,{engine});config.apk=previous_apk;config.package=previous_package;
}
TEST_CASE("source-triggered host capture uses the actual decoded media stream" * doctest::skip()) {
  REQUIRE(audio::Backend::get().use_null_device());
  auto file=std::make_shared<RegionFile>();media::Player player;
  REQUIRE(player.source(input(file))==0);REQUIRE(player.prepare()==0);
  player.loop(true);REQUIRE(player.start()==0);
  std::this_thread::sleep_for(std::chrono::milliseconds(400));
  CHECK(player.stream()->non_silent_written>0);
  CHECK(player.stream()->frames_read>0);
  player.release();
}

namespace {
media::Input video_input(const char* path=VENTURE_VIDEO_FIXTURE) {
  std::ifstream file(path,std::ios::binary);
  auto bytes=std::make_shared<std::vector<char>>(std::istreambuf_iterator<char>(file),std::istreambuf_iterator<char>());
  return {static_cast<std::int64_t>(bytes->size()),[bytes](void* out,std::uint64_t size,std::int64_t offset)->std::int64_t {
    if(offset<0 || std::uint64_t(offset)>bytes->size())return -1;
    size=std::min<std::uint64_t>(size,bytes->size()-offset);std::memcpy(out,bytes->data()+offset,size);return size;
  }};
}
}
TEST_CASE("Container-only color tags reach the decoder and the NDK output format") {
  const auto path=std::string(VENTURE_FIXTURE_DIR)+"/pattern-color.mkv";
  media::Extractor extractor;REQUIRE(extractor.open(video_input(path.c_str()))==0);
  REQUIRE(extractor.select(0)==0);
  const auto& track=extractor.tracks().at(0);
  REQUIRE(track.color_standard==1);
  REQUIRE(track.color_transfer==3);
  REQUIRE(track.color_range==1);
  SUBCASE("decoder") {
    bool nv12=false;
    SUBCASE("RGBA") {}
    SUBCASE("NV12") {nv12=true;}
    media::Decoder decoder;REQUIRE(decoder.configure(track)==0);
    media::VideoFrame frame;
    int status=0;
    while(extractor.sample().track>=0 && !status) {
      REQUIRE(decoder.send(&extractor.sample())==0);
      extractor.advance();
      status=decoder.receive(&frame,INT64_MIN,0,0,nv12);
    }
    if(!status) {
      REQUIRE(decoder.send(nullptr)==0);
      status=decoder.receive(&frame,INT64_MIN,0,0,nv12);
    }
    REQUIRE(status==1);
    REQUIRE(frame.width==128);
    REQUIRE(frame.height==72);
    // The cyan patch in the first picture has Y=170, Cb=166, Cr=16.
    const int offset=16*128+120;
    if(nv12) {
      CHECK(std::abs(int(frame.rgba.at(offset))-162)<=2);
      CHECK(std::abs(int(frame.rgba.at(128*72+8*128+120))-161)<=2);
      CHECK(std::abs(int(frame.rgba.at(128*72+8*128+121))-30)<=2);
    } else {
      CHECK(frame.rgba.at(offset*4)<=3);
      CHECK(std::abs(int(frame.rgba.at(offset*4+1))-215)<=4);
      CHECK(std::abs(int(frame.rgba.at(offset*4+2))-241)<=4);
    }
  }
  SUBCASE("NDK") {
    std::ifstream input(path,std::ios::binary);
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(input)),{});
    auto file=std::make_shared<MemoryFile>(std::move(bytes));
    auto fd=hle::libc::FdTable::get().insert(file);
    const auto ex=static_cast<GuestAddr>(call("AMediaExtractor_new"));
    REQUIRE(call("AMediaExtractor_setDataSourceFd",{ex,std::uint64_t(fd),0,file->bytes.size()})==0);
    const auto format=static_cast<GuestAddr>(call("AMediaExtractor_getTrackFormat",{ex,0}));
    const auto codec=static_cast<GuestAddr>(call("AMediaCodec_createDecoderByType",{h2g("video/avc")}));
    REQUIRE(call("AMediaCodec_configure",{codec,format,0,0,0})==0);
    const auto output=static_cast<GuestAddr>(call("AMediaCodec_getOutputFormat",{codec}));
    auto color=[](GuestAddr fmt,const char* key) {
      std::int32_t value=-1;
      call("AMediaFormat_getInt32",{fmt,h2g(key),h2g(&value)});
      return value;
    };
    CHECK(color(format,"color-range")==1);
    CHECK(color(output,"color-range")==2);
    CHECK(color(output,"color-standard")==1);
    CHECK(color(output,"color-transfer")==3);
    REQUIRE(call("AMediaFormat_delete",{output})==0);
    REQUIRE(call("AMediaCodec_delete",{codec})==0);
    REQUIRE(call("AMediaFormat_delete",{format})==0);
    REQUIRE(call("AMediaExtractor_delete",{ex})==0);
    hle::libc::FdTable::get().close(fd);
  }
}
TEST_CASE("Raw and AVI AVC apply packet times after B-frame reordering across flush") {
  const char* file="/pattern.h264";
  SUBCASE("raw bitstream cadence") {}
  SUBCASE("AVI decode timestamps") {file="/pattern-avi.avi";}
  const auto path=std::string(VENTURE_FIXTURE_DIR)+file;
  media::Extractor extractor;REQUIRE(extractor.open(video_input(path.c_str()))==0);
  REQUIRE(extractor.tracks().size()==1);
  auto track=extractor.tracks().front();
  REQUIRE(track.packet_clock);
  REQUIRE(extractor.select(0)==0);
  media::Decoder decoder;
  REQUIRE(decoder.configure(track)==0);
  // Flush with a queued tick that must never reach the next output.
  auto pending=extractor.sample();pending.time_us=10000000;
  REQUIRE(decoder.send(&pending)==0);
  decoder.flush();
  int packets=0,frames=0;
  bool draining=false;
  while(true) {
    media::VideoFrame frame;
    auto status=decoder.receive(&frame);
    if(status==-1)break;
    REQUIRE(status>=0);
    if(status==1) {
      CHECK(frame.time_us==(frames*1000000LL+6)/12);
      ++frames;
    } else if(extractor.sample().track>=0) {
      CHECK(extractor.sample().time_us==(packets*1000000LL+6)/12);
      ++packets;
      REQUIRE(decoder.send(&extractor.sample())==0);
      extractor.advance();
    } else {
      REQUIRE_FALSE(draining);
      REQUIRE(decoder.send(nullptr)==0);
      draining=true;
    }
  }
  CHECK(packets==12);CHECK(frames==12);
}
TEST_CASE("Format changes follow queued pictures and preserve held Surface buffers") {
  std::string path=std::string(VENTURE_FIXTURE_DIR)+"/pattern-switch.";
  SUBCASE("AVC with B pictures") { path+="h264"; }
  SUBCASE("AV1 with a larger sequence followed by a change to 10 bit") { path+="ivf"; }
  media::Extractor extractor;
  REQUIRE(extractor.open(video_input(path.c_str()))==0);
  REQUIRE(extractor.select(0)==0);
  auto track=extractor.tracks().front();
  std::vector<media::Sample> packets;
  while(extractor.sample().track>=0){packets.push_back(extractor.sample());extractor.advance();}
  REQUIRE(packets.size()==18);
  const auto dims=[](int i) {return i>=6 && i<12?std::pair{192,108}:std::pair{128,72};};
  for(bool surface:{false,true}) {
    CAPTURE(surface);
    media::Codec codec;
    media::Codec::Sink sink;
    if(surface)sink=[](media::VideoFrame&){return 0;};
    REQUIRE(codec.configure(track,std::move(sink))==0);
    REQUIRE(codec.start()==0);
    for(int pass=0;pass<2;++pass) {
      if(pass)REQUIRE(codec.flush(true)==0);
      int sent=0,received=0,formats=0;
      std::int64_t held=-1;
      bool eos=false;
      const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(10);
      while(!eos && std::chrono::steady_clock::now()<end) {
        // Keep the decoder ahead, including the first pictures of the next GOP.
        while(sent<=18 && codec.input(0)==0) {
          if(sent==18)REQUIRE(codec.queue(0,0,0,0,4)==0);
          else {
            const auto& sample=packets[sent];
            auto input=codec.input_buffer(0);
            REQUIRE(input.size()>=sample.bytes.size());
            std::copy(sample.bytes.begin(),sample.bytes.end(),input.begin());
            REQUIRE(codec.queue(0,0,sample.bytes.size(),sample.time_us,0)==0);
          }
          ++sent;
        }
        media::Codec::Info info;
        auto index=codec.output(&info,5000);
        if(index==-1)continue;
        const auto [w,h]=dims(received);
        if(index==-2) {
          CHECK(received==6*formats);
          ++formats;
          CHECK(codec.format().width==w);CHECK(codec.format().height==h);
          continue;
        }
        REQUIRE(index>=0);
        eos=(info.flags&4)!=0;
        if(!eos) {
          CHECK(formats==received/6+1);
          CHECK(codec.format(index).width==w);CHECK(codec.format(index).height==h);
          REQUIRE(received<int(packets.size()));
          CHECK(info.time==packets[received].time_us);
          if(!surface) {
            REQUIRE(info.size==w*h*3/2);
            CHECK(codec.output_buffer(index).size()==std::size_t(info.size));
          }
          if(held>=0) {
            const auto [old_w,old_h]=dims(received-1);
            CHECK(codec.format(held).width==old_w);CHECK(codec.format(held).height==old_h);
            REQUIRE(codec.release(held,false)==0);held=-1;
          }
          ++received;
          if(surface && (received==6 || received==12)){held=index;continue;}
        }
        REQUIRE(codec.release(index,false)==0);
      }
      REQUIRE(eos);CHECK(received==18);CHECK(formats==3);
    }
  }
}
TEST_CASE("video decoder preserves B-frame presentation times and converts padded YUV rows") {
  bool scale=false;
  auto library=media::Library::get();
  media::Extractor extractor;REQUIRE(extractor.open(video_input())==0);
  REQUIRE(extractor.tracks().size()==1);auto track=extractor.tracks()[0];
  CHECK(track.mime=="video/avc");REQUIRE(extractor.select(0)==0);
  SUBCASE("source dimensions"){scale=false;}
  SUBCASE("fixed Surface dimensions and resize"){scale=true;}
  SUBCASE("large AVC configuration drains even when there are fewer frames than workers") {
    // Exercise the 8K thread budget without a large fixture. The SPS in the
    // sample supplies the actual (small) decoded extent.
    track.width=8192;track.height=4096;
  }
  SUBCASE("hardware rejects the first AVC packet before producing a picture") {
    // Override only this decoder's dispatch table. Use a refcounted marker
    // for the failed device and never submit it to FFmpeg for decoding.
    library=std::make_shared<media::Library>(paths::executable().parent_path());
    REQUIRE(library->available());
    library->impl->avcodec_open2=[](AVCodecContext* ctx,const AVCodec* codec,AVDictionary** options) {
      auto& api=*media::Library::get()->impl;
      auto status=api.avcodec_open2(ctx,codec,options);
      if(status<0)return status;
      auto packet=api.av_packet_alloc();
      REQUIRE(packet);
      REQUIRE(api.av_new_packet(packet,1)==0);
      ctx->hw_device_ctx=api.av_buffer_ref(packet->buf);
      api.av_packet_free(&packet);
      REQUIRE(ctx->hw_device_ctx);
      return status;
    };
    library->impl->avcodec_send_packet=[](AVCodecContext* ctx,const AVPacket* packet) {
      if(ctx->hw_device_ctx)return AVERROR_INVALIDDATA;
      return media::Library::get()->impl->avcodec_send_packet(ctx,packet);
    };
  }
  media::Decoder decoder(library);REQUIRE(decoder.configure(track)==0);
  if(library!=media::Library::get())library->impl->avcodec_open2=media::Library::get()->impl->avcodec_open2;
  int count=0;std::int64_t previous=-1;bool drain=false;
  std::uint64_t first=0,last=0;
  for(int budget=0;budget<100;++budget) {
    auto width=scale?(count<6?32:16):128,height=scale?(count<6?18:9):72;
    media::VideoFrame frame;auto result=decoder.receive(&frame,std::numeric_limits<std::int64_t>::min(),width,height);
    if(result==-1)break;REQUIRE(result>=0);
    if(result==1) {
      REQUIRE(frame.width==width);REQUIRE(frame.height==height);REQUIRE(frame.rgba.size()==std::size_t(width*height*4));
      CHECK(frame.time_us>previous);previous=frame.time_us;
      std::uint64_t sum=0;for(std::size_t i=0;i<frame.rgba.size();i+=4){sum+=frame.rgba[i];CHECK(frame.rgba[i+3]==255);}
      if(!count)first=sum;last=sum;++count;
    } else if(extractor.sample().track>=0) {
      REQUIRE(decoder.send(&extractor.sample())==0);extractor.advance();
    } else {REQUIRE_FALSE(drain);REQUIRE(decoder.send(nullptr)==0);drain=true;}
  }
  CHECK(count==12);CHECK(previous==916667);CHECK(first!=last);
  decoder.flush();REQUIRE(extractor.seek(0,0)==0);REQUIRE(decoder.send(&extractor.sample())==0);
}
TEST_CASE("GPU surfaces are held through the last consumer and recycled under load") {
  struct Slot { gfx::SharedImage shared; };
  media::SurfacePool<Slot> pool;
  int allocations=0;
  auto create=[&] {
    auto slot=std::make_shared<Slot>();
    slot->shared.id=++allocations;
    return slot;
  };
  std::array<std::shared_ptr<Slot>,4> pictures;
  for(auto& picture:pictures) {
    picture=pool.acquire(create);
    REQUIRE(picture);
  }
  auto copy=pictures[1];
  pictures[1].reset();
  auto waiting=std::async(std::launch::async,[&] {return pool.acquire(create);});
  CHECK(waiting.wait_for(std::chrono::milliseconds(2))==std::future_status::timeout);
  copy.reset();
  auto next=waiting.get();
  REQUIRE(next);
  CHECK(next->shared.id==2);
  CHECK(allocations==4);
  auto allocation=next->shared.allocation;
  pool={}; // Consumer retains just its own allocation after a resize.
  CHECK_FALSE(allocation.expired());
  next.reset();
  CHECK(allocation.expired());
}

TEST_CASE("Creating a GPU surface cannot block the retirement of another slot") {
  struct Slot { gfx::SharedImage shared; };
  media::SurfacePool<Slot> pool;
  auto first=pool.acquire([] {return std::make_shared<Slot>();});
  REQUIRE(first);
  // The driver can wait for memory to be freed during allocation.
  std::promise<void> creating,retired;
  auto signal=retired.get_future();
  auto making=std::async(std::launch::async,[&] {
    return pool.acquire([&]() -> std::shared_ptr<Slot> {
      creating.set_value();
      if(signal.wait_for(std::chrono::seconds(3))!=std::future_status::ready)return {};
      return std::make_shared<Slot>();
    });
  });
  creating.get_future().wait();
  first.reset();
  retired.set_value();
  REQUIRE(making.get());
  // A failed allocation must not leak a reservation.
  media::SurfacePool<Slot> empty;
  for(int i=0;i<5;++i) {
    bool timeout=false;
    CHECK_FALSE(empty.acquire([] {return std::shared_ptr<Slot>{};},&timeout));
    CHECK_FALSE(timeout);
  }
  CHECK(empty.acquire([] {return std::make_shared<Slot>();}));
}

TEST_CASE("Ordered SurfaceTexture release waits for a latch or playback cancellation") {
  using namespace std::chrono;
  auto window=std::shared_ptr<android::NativeWindow>(android::create_native_window(4,2),android::release);
  REQUIRE(window);
  std::promise<void> posted;
  {
    std::lock_guard lock(window->lock);
    window->image_consumer=true;
    window->texture_listening=true;
    window->frame_available=[&]{posted.set_value();};
  }
  auto sink=media::codec_surface(window).first;
  media::VideoFrame frame;
  frame.width=4;frame.height=2;frame.rgba.resize(32);
  std::stop_source playback;
  frame.cancelled=playback.get_token();
  frame.render_timestamp_ns=0;
  frame.ordered=true;
  auto presenting=std::async(std::launch::async,[&]{return sink(frame);});
  REQUIRE(posted.get_future().wait_for(test::hang_timeout)==std::future_status::ready);
  REQUIRE(presenting.wait_for(milliseconds(1))==std::future_status::timeout);
  SUBCASE("consumer acquired this frame") {
    std::lock_guard lock(window->lock);
    REQUIRE(window->frame);
    CHECK(window->frame->timestamp_ns==0);
    window->texture_serial=window->frame->serial;
    window->texture_latched.notify_all();
  }
  SUBCASE("flush stops a paused consumer") {playback.request_stop();}
  SUBCASE("a listener was removed") {
    std::lock_guard lock(window->lock);
    window->texture_listening=false;
    window->texture_latched.notify_all();
  }
  REQUIRE(presenting.get()==0);
  // A delayed release from the previous playback cannot overwrite it.
  playback.request_stop();
  frame.render_timestamp_ns=123456;
  REQUIRE(sink(frame)==0);
  CHECK(window->frame->timestamp_ns==0);
  window->frame_available={};
}

TEST_CASE("bounded video codec owns buffers across flush EOS surface change and release") {
  media::Extractor extractor;REQUIRE(extractor.open(video_input())==0);REQUIRE(extractor.select(0)==0);
  media::Codec codec;media::Codec::Info info;
  CHECK(codec.start()==media::bad_state);CHECK(codec.flush()==media::bad_state);
  CHECK(codec.input(0)==media::bad_state);
  std::atomic<int> delivered{0},replacement{0};std::atomic<bool> off_thread{false};
  auto caller=std::this_thread::get_id();
  REQUIRE(codec.configure(extractor.tracks()[0],[&](const media::VideoFrame& frame) {
    CHECK(frame.rgba.size()==128*72*4);off_thread=std::this_thread::get_id()!=caller;++delivered;return 0;
  })==0);
  REQUIRE(codec.start()==0);CHECK(codec.format().color_format==media::color_surface);CHECK(codec.start()==media::bad_state);
  CHECK(codec.configure(extractor.tracks()[0])==media::bad_state);
  REQUIRE(codec.input(0)==0);CHECK(codec.input(0)==-1);
  CHECK_FALSE(codec.input_buffer(0).empty());REQUIRE(codec.flush()==0);
  CHECK(codec.input_buffer(0).empty());CHECK(codec.queue(0,0,1,0,0)==media::bad_state);
  std::vector<std::int64_t> owned;
  auto first_deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
  // Reordering and frame threading may need more than four compressed
  // packets before the first picture. Keep driving both sides of the API.
  // Renderers can ask for several pictures without releasing the previous
  // one. A single outstanding slot deadlocks the demux and render threads.
  while(owned.size()<4 && std::chrono::steady_clock::now()<first_deadline) {
    if(extractor.sample().track>=0 && codec.input(1000)==0) {
      auto buffer=codec.input_buffer(0);auto packet=extractor.sample();
      std::copy(packet.bytes.begin(),packet.bytes.end(),buffer.begin());
      REQUIRE(codec.queue(0,0,packet.bytes.size(),packet.time_us,0)==0);extractor.advance();
    }
    auto index=codec.output(&info,1000);
    if(index>=0) {
      REQUIRE(std::find(owned.begin(),owned.end(),index)==owned.end());
      CHECK(codec.output_buffer(index).empty());
      owned.push_back(index);
    }
  }
  REQUIRE(owned.size()==4);
  CHECK(codec.output(&info,0)==-1);
  REQUIRE(codec.release(owned[2],false)==0);
  CHECK(codec.release(owned[2],false)==media::invalid);
  REQUIRE(codec.flush()==0);
  for(auto index:owned)CHECK(codec.release(index,true)==media::invalid);
  REQUIRE(extractor.seek(0,0)==0);
  int frames=0;bool sent_eos=false,got_eos=false;
  auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
  while(!got_eos && std::chrono::steady_clock::now()<deadline) {
    auto input_index=sent_eos?-1:codec.input(1000);
    if(input_index==0) {
      auto& packet=extractor.sample();auto buffer=codec.input_buffer(0);
      if(packet.track>=0) {
        REQUIRE(packet.bytes.size()<=buffer.size());std::copy(packet.bytes.begin(),packet.bytes.end(),buffer.begin());
        REQUIRE(codec.queue(0,0,packet.bytes.size(),packet.time_us,0)==0);extractor.advance();
      } else {REQUIRE(codec.queue(0,0,0,1000000,4)==0);sent_eos=true;}
    }
    auto index=codec.output(&info,1000);if(index==-2 || index==-1)continue;REQUIRE(index==0);
    got_eos=(info.flags&4)!=0;
    if(!got_eos) {
      ++frames;REQUIRE(info.size==128*72*4);
      if(frames==6)REQUIRE(codec.surface([&](const media::VideoFrame&){++replacement;return 0;})==0);
    }
    REQUIRE(codec.release(0,true)==0);CHECK(codec.release(0,false)==media::invalid);
  }
  CHECK(got_eos);CHECK(frames==12);
  while(replacement<7 && std::chrono::steady_clock::now()<deadline)std::this_thread::yield();
  CHECK(off_thread);CHECK(delivered==5);CHECK(replacement==7);
  REQUIRE(codec.flush()==0);REQUIRE(codec.input(10000)==0);
  REQUIRE(codec.stop()==0);CHECK(codec.output(&info,0)==media::bad_state);
  REQUIRE(codec.start()==0);REQUIRE(codec.input(0)==0);
  // Destruction with an outstanding input buffer joins the worker.
}

TEST_CASE("Surface video codec converts only rendered pictures, at the consumer's size and time") {
  // An 8K movie on an XR Surface swapchain (Batman: Arkham Shadow) missed
  // every deadline converting each decoded picture at source size, dropped or not.
  media::Extractor extractor;REQUIRE(extractor.open(video_input())==0);REQUIRE(extractor.select(0)==0);
  media::Codec codec;std::atomic<int> presented{0},early{0};std::mutex mutex;std::vector<std::int64_t> shown,timestamps;
  std::stop_token playback;
  REQUIRE(codec.configure(extractor.tracks()[0],[&](media::VideoFrame& frame) {
    CHECK(frame.width==32);CHECK(frame.height==18);CHECK(frame.rgba.size()==32*18*4);
    {std::lock_guard lock(mutex);shown.push_back(frame.time_us);timestamps.push_back(frame.surface_timestamp_ns());
      playback=frame.cancelled;}
    ++presented;frame.rgba={};return 0;
  },[]{return std::pair{32,18};})==0);
  REQUIRE(codec.start()==0);
  media::Codec::Info info;int outputs=0,rendered=0;bool sent_eos=false,got_eos=false;
  std::vector<std::int64_t> expected,expected_timestamps;
  auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
  while(!got_eos && std::chrono::steady_clock::now()<deadline) {
    if(!sent_eos && codec.input(1000)==0) {
      auto& packet=extractor.sample();auto buffer=codec.input_buffer(0);
      if(packet.track>=0){std::copy(packet.bytes.begin(),packet.bytes.end(),buffer.begin());
        REQUIRE(codec.queue(0,0,packet.bytes.size(),packet.time_us,0)==0);extractor.advance();}
      else{REQUIRE(codec.queue(0,0,0,1000000,4)==0);sent_eos=true;}
    }
    auto index=codec.output(&info,1000);if(index!=0)continue;
    got_eos=(info.flags&4)!=0;
    if(got_eos){REQUIRE(codec.release(0,false)==0);break;}
    // Source-size output format; no ByteBuffer for Surface output.
    CHECK(codec.format().width==128);CHECK(info.size==128*72*4);CHECK(codec.output_buffer(0).empty());
    if(outputs++%2) {REQUIRE(codec.release(0,false)==0);continue;}
    auto now=std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    const std::int64_t at=rendered?now+20000000:0;
    expected.push_back(info.time);expected_timestamps.push_back(at);++rendered;
    REQUIRE(codec.release(0,true,at)==0);
    // Released pictures appear at their release time, not before.
    while(presented<rendered && std::chrono::steady_clock::now()<deadline)std::this_thread::yield();
    if(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()<at)++early;
  }
  CHECK(got_eos);CHECK(outputs==12);CHECK(rendered==6);CHECK(presented==6);CHECK(early==0);
  {std::lock_guard lock(mutex);CHECK(shown==expected);CHECK(timestamps==expected_timestamps);}
  REQUIRE(playback.stop_possible());
  CHECK_FALSE(playback.stop_requested());
  REQUIRE(codec.flush()==0);
  CHECK(playback.stop_requested());
}
TEST_CASE("ByteBuffer AVC playback reuses released frames and drains through EOS") {
  // Optional local 4XVR stress clip: single video track, one sample per frame.
  const auto* path=std::getenv("VENTURE_TEST_AVC_CLIP");
  media::Extractor extractor;REQUIRE(extractor.open(video_input(path?path:VENTURE_VIDEO_FIXTURE))==0);
  REQUIRE(extractor.select(0)==0);
  auto track=extractor.tracks()[0];REQUIRE(track.mime=="video/avc");
  media::Codec codec;REQUIRE(codec.configure(track)==0);REQUIRE(codec.start()==0);
  int sent=0,received=0;
  std::vector<std::uintptr_t> storage;
  bool drained=false,eos=false,reused=false;
  auto begin=std::chrono::steady_clock::now(),warm=begin;
  while(!eos && std::chrono::steady_clock::now()-begin<std::chrono::seconds(60)) {
    if(!drained && codec.input(0)==0) {
      const auto& packet=extractor.sample();
      if(packet.track<0){REQUIRE(codec.queue(0,0,0,0,4)==0);drained=true;}
      else {
        auto input=codec.input_buffer(0);REQUIRE(packet.bytes.size()<=input.size());
        std::copy(packet.bytes.begin(),packet.bytes.end(),input.begin());
        REQUIRE(codec.queue(0,0,packet.bytes.size(),packet.time_us,0)==0);
        ++sent;extractor.advance();
      }
    }
    media::Codec::Info info;
    auto index=codec.output(&info,1000);
    if(index==-1 || index==-2)continue;
    REQUIRE(index==0);
    eos=(info.flags&4)!=0;
    if(!eos) {
      const auto frame=codec.output_buffer(index);
      REQUIRE(frame.size()==std::size_t(media::nv12_extent(track.width))*media::nv12_extent(track.height)*3/2);
      // Read both mapped planes while the worker is decoding subsequent frames.
      if(path) {
        const auto uv=std::size_t(media::nv12_extent(track.width))*media::nv12_extent(track.height);
        CHECK(frame[uv]!=std::byte{0});
        CHECK(frame[uv+1]!=std::byte{0});
        CHECK(frame[0]!=std::byte{0});
      }
      auto address=reinterpret_cast<std::uintptr_t>(frame.data());
      if(std::find(storage.begin(),storage.end(),address)!=storage.end())reused=true;
      else storage.push_back(address);
      if(++received==8)warm=std::chrono::steady_clock::now();
    }
    REQUIRE(codec.release(index,false)==0);
  }
  CHECK(eos);CHECK(received==sent);CHECK(received>8);CHECK(reused);
  if(path)std::printf("AVC %dx%d: %d frames, %.1f fps after warmup\n",track.width,track.height,received,
    (received-8)/std::chrono::duration<double>(std::chrono::steady_clock::now()-warm).count());
}
TEST_CASE("ByteBuffer video codecs output NV12 as a Quest decoder does") {
  // Unity's Vulkan AndroidVideoMedia reads ByteBuffer frames and converts only
  // YUV formats; it rejected the RGBA format (Batman: Arkham Shadow videos).
  media::Extractor extractor;REQUIRE(extractor.open(video_input())==0);REQUIRE(extractor.select(0)==0);
  media::Codec codec;REQUIRE(codec.configure(extractor.tracks()[0])==0);REQUIRE(codec.start()==0);
  CHECK(codec.format().color_format==media::color_nv12);
  media::Codec::Info info;std::int64_t owned=-1;
  auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(3);
  while(owned<0 && std::chrono::steady_clock::now()<deadline) {
    if(extractor.sample().track>=0 && codec.input(1000)==0) {
      auto buffer=codec.input_buffer(0);auto packet=extractor.sample();
      std::copy(packet.bytes.begin(),packet.bytes.end(),buffer.begin());
      REQUIRE(codec.queue(0,0,packet.bytes.size(),packet.time_us,0)==0);extractor.advance();
    }
    owned=codec.output(&info,1000);
    if(owned==-2)owned=-1;
  }
  REQUIRE(owned==0);REQUIRE(info.size==128*72*3/2);
  auto nv12=codec.output_buffer(0);REQUIRE(nv12.size()==128*72*3/2);
  // The same picture decoded to RGBA gives the BT.601 luma of each pixel.
  media::Extractor again;REQUIRE(again.open(video_input())==0);REQUIRE(again.select(0)==0);
  media::Decoder decoder;REQUIRE(decoder.configure(again.tracks()[0])==0);
  media::VideoFrame rgba;int status=0;
  for(int i=0;i<64 && status!=1;++i) {
    if(again.sample().track>=0){REQUIRE(decoder.send(&again.sample())==0);again.advance();}else if(i==63)decoder.send(nullptr);
    status=decoder.receive(&rgba);
  }
  REQUIRE(status==1);REQUIRE(rgba.time_us==info.time);
  for(auto [x,y]:{std::pair{8,8},{64,36},{120,64}}) {
    auto p=rgba.rgba.data()+(y*128+x)*4;
    auto luma=16+(66*p[0]+129*p[1]+25*p[2]+128)/256;
    CHECK(std::abs(int(std::to_integer<std::uint8_t>(nv12[y*128+x]))-luma)<=8);
  }
  // Every chroma row is written: an all-zero row shows as a green line (#197).
  for(int row=0;row<36;++row) {
    const auto begin=nv12.begin()+128*72+row*128;
    CHECK_MESSAGE(std::any_of(begin,begin+128,[](std::byte b){return b!=std::byte{0};}),"chroma row ",row);
  }
  REQUIRE(codec.release(0,false)==0);
  // The EOS output carries no picture but still has a full-size buffer, as on
  // Android: Unity converts it without checking the pointer.
  bool sent_eos=false,got_eos=false;deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
  while(!got_eos && std::chrono::steady_clock::now()<deadline) {
    if(!sent_eos && codec.input(1000)==0) {
      auto& packet=extractor.sample();auto buffer=codec.input_buffer(0);
      if(packet.track>=0){std::copy(packet.bytes.begin(),packet.bytes.end(),buffer.begin());
        REQUIRE(codec.queue(0,0,packet.bytes.size(),packet.time_us,0)==0);extractor.advance();}
      else{REQUIRE(codec.queue(0,0,0,1000000,4)==0);sent_eos=true;}
    }
    auto index=codec.output(&info,1000);if(index!=0)continue;
    got_eos=(info.flags&4)!=0;
    if(got_eos){CHECK(info.size==0);CHECK(codec.output_buffer(0).size()==128*72*3/2);}
    REQUIRE(codec.release(0,false)==0);
  }
  CHECK(got_eos);
}
TEST_CASE("codec release wakes blocked dequeues retained by concurrent API calls") {
  media::Extractor extractor;REQUIRE(extractor.open(video_input())==0);
  auto codec=std::make_shared<media::Codec>();REQUIRE(codec->configure(extractor.tracks()[0])==0);
  REQUIRE(codec->start()==0);REQUIRE(codec->input(0)==0);
  media::Codec::Info info;REQUIRE(codec->output(&info,0)==-2);
  auto input=std::async(std::launch::async,[codec]{return codec->input(-1);});
  auto output=std::async(std::launch::async,[codec]{media::Codec::Info next;return codec->output(&next,-1);});
  CHECK(input.wait_for(std::chrono::milliseconds(20))==std::future_status::timeout);
  CHECK(output.wait_for(std::chrono::milliseconds(20))==std::future_status::timeout);
  codec->release();codec->release();
  REQUIRE(input.wait_for(std::chrono::seconds(2))==std::future_status::ready);
  REQUIRE(output.wait_for(std::chrono::seconds(2))==std::future_status::ready);
  CHECK(input.get()==media::bad_state);CHECK(output.get()==media::bad_state);
  CHECK(codec->start()==media::bad_state);CHECK(codec->configure(extractor.tracks()[0])==media::bad_state);
}

TEST_CASE("video-only player follows consumed audio time through pause seek loop and teardown") {
  REQUIRE(manual_audio_device());media::Player player;std::atomic<int> frames{0},wraps{0};
  std::atomic<std::int64_t> required_floor{0};
  std::int64_t previous=-1;
  player.surface([&](const media::VideoFrame& frame){CHECK(frame.time_us>=required_floor.load());if(frame.time_us<previous)++wraps;previous=frame.time_us;++frames;return 0;});
  REQUIRE(player.source(video_input())==0);REQUIRE(player.prepare()==0);
  CHECK(player.video_width()==128);CHECK(player.video_height()==72);CHECK(player.duration_us()==1000000);
  player.loop(true);REQUIRE(player.start()==0);
  // The loop ends at the first wrap (about 1 s); the long bound only covers a busy CI runner (none seen in 5 s once).
  auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);
  while(wraps==0 && std::chrono::steady_clock::now()<deadline)pump();
  CHECK(frames>12);CHECK(wraps>0);REQUIRE(player.pause()==0);
  std::this_thread::sleep_for(std::chrono::milliseconds(20));auto paused=frames.load();auto position=player.position_us();
  for(int i=0;i<8;++i)pump();CHECK(frames==paused);CHECK(player.position_us()==position);
  REQUIRE(player.seek(700000)==0);CHECK(player.position_us()==700000);
  required_floor=700000;player.loop(false);REQUIRE(player.start()==0);
  // This is a new playback interval. Time spent establishing the first loop
  // and pausing must not consume the seek/EOS phase's pumping budget. It ends at EOS
  // (about 0.3 s); the long bound only covers a busy CI runner.
  deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);
  while(!player.completed() && std::chrono::steady_clock::now()<deadline)pump();
  CHECK(player.completed());CHECK(player.position_us()==1000000);CHECK(player.error()==0);
  required_floor=0;REQUIRE(player.start()==0);player.release();player.release();CHECK_FALSE(player.playing());
}

TEST_CASE("AV player keeps video on the consumption clock after its shorter audio track ends") {
  REQUIRE(manual_audio_device());media::Player player;
  std::atomic<int> frames{0};std::atomic<std::int64_t> last_pts{-1},ahead_us{0};
  player.surface([&](const media::VideoFrame& frame) {
    ahead_us=std::max(ahead_us.load(),frame.time_us-player.position_us());
    last_pts=frame.time_us;++frames;return 0;
  });
  REQUIRE(player.source(video_input(VENTURE_AV_FIXTURE))==0);REQUIRE(player.prepare()==0);
  REQUIRE(player.duration_us()==1000000);REQUIRE(player.start()==0);
  // Ends at EOS (about 1 s); a busy release runner reached 0.98 s within 5 s once.
  auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);
  while(!player.completed() && std::chrono::steady_clock::now()<deadline)pump();
  CHECK(player.completed());CHECK(player.error()==0);
  CHECK(player.stream()->non_silent_written>0);CHECK(player.position_us()==1000000);
  CHECK(frames>=9);CHECK(last_pts>=750000);CHECK(ahead_us<=0);
  auto stream=player.stream();auto consumed=stream->frames_read.load(),written=stream->frames_written.load();
  auto non_silent=stream->non_silent_written.load();
  player.loop(true);REQUIRE(player.start()==0);
  // The manual device advances 5 ms per pump, independent of host scheduling.
  // Background build admission can stretch each sleep beyond its request.
  deadline=std::chrono::steady_clock::now()+std::chrono::seconds(10);
  while(stream->frames_read-consumed<72000 && std::chrono::steady_clock::now()<deadline)pump();
  REQUIRE(stream->frames_read-consumed>=72000);
  // Two short tones belong to two full one-second AV cycles. Looping the
  // audio track every quarter second would instead make this mostly sound.
  CHECK(stream->non_silent_written-non_silent>0);
  CHECK(stream->non_silent_written-non_silent<std::uint64_t(stream->frames_written-written));
  CHECK(player.error()==0);
  auto loop_position=player.position_us();player.loop(false);CHECK(player.position_us()==loop_position);
  player.release();
}

TEST_CASE("AV player drops late pictures without stopping its audio consumption clock") {
  REQUIRE(manual_audio_device());std::atomic<int> frames{0};std::atomic<std::int64_t> maximum_lag{0};
  media::Player player;
  player.surface([&](const media::VideoFrame& frame) {
    maximum_lag=std::max(maximum_lag.load(),player.position_us()-frame.time_us);++frames;
    std::this_thread::sleep_for(std::chrono::milliseconds(180));return 0;
  });
  REQUIRE(player.source(video_input(VENTURE_AV_FIXTURE))==0);REQUIRE(player.prepare()==0);REQUIRE(player.start()==0);
  auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(30);  // a bound, not a timing check: slow CI runners
  while(!player.completed() && std::chrono::steady_clock::now()<deadline)pump();
  CHECK(player.completed());CHECK(player.error()==0);CHECK(player.position_us()==1000000);
  player.release();CHECK(frames>=4);
  // One manual-device quantum may elapse between scheduler and observation.
  CHECK(maximum_lag<=55000);
}

TEST_CASE("WebM VP9 uses container duration and outputs ordered RGBA frames") {
  media::Extractor extractor;REQUIRE(extractor.open(video_input(VENTURE_VP9_FIXTURE))==0);
  REQUIRE(extractor.tracks().size()==1);auto track=extractor.tracks()[0];
  CHECK(track.mime=="video/x-vnd.on2.vp9");CHECK(track.duration_us==1000000);
  REQUIRE(extractor.select(0)==0);media::Decoder decoder;REQUIRE(decoder.configure(track)==0);
  int frames=0;std::int64_t previous=-1;bool draining=false,eos=false;
  for(int budget=0;budget<100;++budget) {
    media::VideoFrame frame;auto result=decoder.receive(&frame);
    if(result==-1){eos=true;break;}REQUIRE(result>=0);
    if(result==1){CHECK(frame.rgba.size()==128*72*4);CHECK(frame.time_us>previous);previous=frame.time_us;++frames;}
    else if(extractor.sample().track>=0){REQUIRE(decoder.send(&extractor.sample())==0);extractor.advance();}
    else {REQUIRE_FALSE(draining);REQUIRE(decoder.send(nullptr)==0);draining=true;}
  }
  CHECK(frames==12);CHECK(eos);
  media::Player player;REQUIRE(player.source(video_input(VENTURE_VP9_FIXTURE))==0);
  REQUIRE(player.prepare()==0);CHECK(player.duration_us()==1000000);REQUIRE(player.seek(500000)==0);player.release();
}
TEST_CASE("native-window frame notification unlocks before callback and preserves explicit zero PTS") {
  auto window=android::create_native_window(16,8);REQUIRE(window);
  std::atomic<int> notifications{0};
  {std::lock_guard lock(window->lock);window->image_consumer=true;window->frame_available=[&]{std::lock_guard lock(window->lock);++notifications;};}
  android::WindowBuffer buffer;REQUIRE(android::lock_window(window,&buffer,nullptr)==0);
  std::memset(g2h(buffer.bits),255,16*8*4);REQUIRE(android::unlock_window(window)==0);
  CHECK(notifications==1);CHECK(window->frame->timestamp_ns>0);
  auto pixels=window->frame->rgba;
  REQUIRE(android::publish_window_rgba(window,pixels,16,8,false,0)==0);
  CHECK(notifications==2);CHECK(window->frame->timestamp_ns==0);
  REQUIRE(android::publish_window_rgba(window,pixels,16,8)==0);
  CHECK(notifications==3);CHECK(window->frame->timestamp_ns>0);
  {std::lock_guard lock(window->lock);window->frame_available={};}
  android::release(window);
}
TEST_CASE("GPU video pictures reach only windows whose consumer imports shared images") {
  auto window=android::create_native_window(16,8);REQUIRE(window);
  std::atomic<int> notifications{0};
  {std::lock_guard lock(window->lock);window->image_consumer=true;window->fixed_consumer_extent=true;
   window->frame_available=[&]{++notifications;};}
  auto image=std::make_shared<gfx::SharedImage>();image->width=16;image->height=8;
  // A CPU consumer is told to take pixels and refuses a GPU picture.
  CHECK_FALSE(android::window_shared_image_consumer(window));
  media::Codec::Target target(android::window_consumer_extent(window),android::window_shared_image_consumer(window));
  CHECK(target.width==16);CHECK(target.height==8);CHECK_FALSE(target.shared_image);
  CHECK(android::publish_window_image(window,image,16,8,5)<0);
  CHECK(notifications==0);
  {std::lock_guard lock(window->lock);window->shared_image_consumer=true;}
  CHECK(android::window_shared_image_consumer(window));
  REQUIRE(android::publish_window_image(window,image,16,8,5)==0);
  CHECK(notifications==1);
  {
    std::lock_guard lock(window->lock);
    REQUIRE(window->frame);
    CHECK(window->frame->image==image);CHECK(window->frame->rgba.empty());
    CHECK(window->frame->timestamp_ns==5);CHECK(window->frame->serial==1);
  }
  // The producer reuses its image once the window lets go of the frame.
  std::weak_ptr<const gfx::SharedImage> held=image;image.reset();
  CHECK_FALSE(held.expired());
  std::vector<std::uint8_t> pixels(16*8*4);
  REQUIRE(android::publish_window_rgba(window,pixels,16,8)==0);
  CHECK(held.expired());
  {std::lock_guard lock(window->lock);window->frame_available={};}
  android::release(window);
}
TEST_CASE("AImageReader queues window frames as CPU images in RGBA and YUV_420_888") {
  GuestAddr reader=0;
  CHECK(call("AImageReader_new",{4,2,0x100,2,h2g(&reader)})==-10002);CHECK(reader==0);  // JPEG
  REQUIRE(call("AImageReader_new",{4,2,1,2,h2g(&reader)})==0);REQUIRE(reader);
  std::int32_t value=0;REQUIRE(call("AImageReader_getMaxImages",{reader,h2g(&value)})==0);CHECK(value==2);
  GuestAddr window=0;REQUIRE(call("AImageReader_getWindow",{reader,h2g(&window)})==0);
  auto* native=android::native_window_from_guest(window);REQUIRE(native);
  GuestAddr image=0;CHECK(call("AImageReader_acquireNextImage",{reader,h2g(&image)})==-30001);
  std::vector<std::uint8_t> pixels(4*2*4);
  for(std::uint8_t frame=1;frame<=3;++frame) {
    std::fill(pixels.begin(),pixels.end(),frame);
    REQUIRE(android::publish_window_rgba(native,pixels,4,2,false,frame*1000)==0);
  }
  // Two frames fit the queue; the latest drops the rest.
  REQUIRE(call("AImageReader_acquireLatestImage",{reader,h2g(&image)})==0);REQUIRE(image);
  std::int64_t time=0;REQUIRE(call("AImage_getTimestamp",{image,h2g(&time)})==0);CHECK(time==3000);
  REQUIRE(call("AImage_getNumberOfPlanes",{image,h2g(&value)})==0);CHECK(value==1);
  REQUIRE(call("AImage_getPlaneRowStride",{image,0,h2g(&value)})==0);CHECK(value==16);
  GuestAddr data=0;std::int32_t length=0;
  REQUIRE(call("AImage_getPlaneData",{image,0,h2g(&data),h2g(&length)})==0);
  REQUIRE(length==32);CHECK(g2h<std::uint8_t>(data)[31]==3);
  GuestAddr none=0;CHECK(call("AImageReader_acquireNextImage",{reader,h2g(&none)})==-30001);
  GuestAddr first_buffer=0,second_buffer=0,reused=0;
  REQUIRE(call("AImage_getHardwareBuffer",{image,h2g(&first_buffer)})==0);
  REQUIRE(first_buffer);
  for(int n=0;n<2;++n)REQUIRE(android::publish_window_rgba(native,pixels,4,2)==0);
  GuestAddr second=0,third=0;
  REQUIRE(call("AImageReader_acquireNextImage",{reader,h2g(&second)})==0);
  REQUIRE(call("AImage_getHardwareBuffer",{second,h2g(&second_buffer)})==0);
  CHECK(second_buffer!=first_buffer);
  CHECK(call("AImageReader_acquireNextImage",{reader,h2g(&third)})==-30002);  // maxImages acquired
  call("AImage_delete",{image});
  REQUIRE(call("AImageReader_acquireNextImage",{reader,h2g(&third)})==0);
  REQUIRE(call("AImage_getHardwareBuffer",{third,h2g(&reused)})==0);
  CHECK(reused==first_buffer);  // only the released image's slot is available
  call("AImage_delete",{second});call("AImage_delete",{third});
  call("AImageReader_delete",{reader});
  CHECK(call("AImageReader_getWindow",{reader,h2g(&window)})==-10003);

  REQUIRE(call("AImageReader_new",{2,2,0x23,1,h2g(&reader)})==0);
  REQUIRE(call("AImageReader_getWindow",{reader,h2g(&window)})==0);
  pixels.assign(2*2*4,0);
  for(int n=0;n<4;++n){pixels[n*4]=255;pixels[n*4+3]=255;}  // red
  REQUIRE(android::publish_window_rgba(android::native_window_from_guest(window),pixels,2,2)==0);
  REQUIRE(call("AImageReader_acquireNextImage",{reader,h2g(&image)})==0);
  REQUIRE(call("AImage_getNumberOfPlanes",{image,h2g(&value)})==0);CHECK(value==3);
  REQUIRE(call("AImage_getPlaneData",{image,0,h2g(&data),h2g(&length)})==0);CHECK(length==4);
  CHECK(g2h<std::uint8_t>(data)[0]==82);  // BT.601 limited-range red
  REQUIRE(call("AImage_getPlaneData",{image,2,h2g(&data),h2g(&length)})==0);CHECK(length==1);
  CHECK(g2h<std::uint8_t>(data)[0]==240);
  call("AImage_delete",{image});call("AImageReader_delete",{reader});
}
TEST_CASE("AImageReader announces frames to its listener on its own thread") {
  GuestAddr reader=0;REQUIRE(call("AImageReader_new",{2,2,1,2,h2g(&reader)})==0);
  std::atomic<int> calls{0};std::atomic<GuestAddr> seen{0};
  auto callback=test::android_callback([&](const GuestCallArgs& args){
    calls+=int(args.integers[0]);seen=args.integers[1];return GuestCallResult{};});
  GuestAddr listener[2]{7,callback};
  REQUIRE(call("AImageReader_setImageListener",{reader,h2g(listener)})==0);
  GuestAddr window=0;REQUIRE(call("AImageReader_getWindow",{reader,h2g(&window)})==0);
  std::vector<std::uint8_t> pixels(2*2*4,9);
  REQUIRE(android::publish_window_rgba(android::native_window_from_guest(window),pixels,2,2)==0);
  REQUIRE(test::wait_until([&]{return calls.load()==7;}));CHECK(seen==reader);
  call("AImageReader_delete",{reader});test::android_remove_callback(callback);
}
