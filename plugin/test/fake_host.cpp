// SPDX-License-Identifier: MIT
// A stand-in for TouchDesigner: loads the finished DLL through its real entry
// points and cooks it, using the same headers and C++ ABI.
#include "TOP_CPlusPlusBase.h"
#include "CHOP_CPlusPlusBase.h"
extern "C" {
void *__stdcall LoadLibraryA(const char *); void *__stdcall GetProcAddress(void *, const char *); unsigned __stdcall GetLastError();
void __stdcall Sleep(unsigned); int printf(const char *, ...); int puts(const char *); void exit(int); int atoi(const char *); void *malloc(unsigned long long); void *calloc(unsigned long long, unsigned long long); void free(void *);
}
#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
using namespace TD;
struct Str final : OP_String { char s[600] = ""; Str() {} ~Str() {} void setString(const char *v) override { size_t n = strlen(v); if (n > 599) n = 599; memcpy(s, v, n); s[n] = 0; } };
struct Par { char name[32]; char kind; double value; const char *text; };
static Par sets[2][40]; static int counts[2], node_now;  // parameters of the TOP and the CHOP
#define pars sets[node_now]
#define npars counts[node_now]
static Par &par(const char *n) { for (int i = 0; i < npars; ++i) if (!strcmp(pars[i].name, n)) return pars[i]; printf("unknown parameter %s\n", n); exit(1); return pars[0]; }
static bool good_name(const char *n) { if (*n < 'A' || *n > 'Z') return false; for (++n; *n; ++n) if (!((*n >= 'a' && *n <= 'z') || (*n >= '0' && *n <= '9'))) return false; return true; }
static OP_ParAppendResult add(const char *n, char k, double v) { CHECK(good_name(n)); for (int i = 0; i < npars; ++i) CHECK(strcmp(pars[i].name, n)); Par &p = pars[npars++]; memcpy(p.name, n, strlen(n) + 1); p.kind = k; p.value = v; p.text = ""; return OP_ParAppendResult::Success; }
#define NO(T) { printf("unexpected call, line %d\n", __LINE__); exit(1); return T(); }
typedef OP_ParAppendResult R; typedef const OP_NumericParameter &N; typedef const OP_StringParameter &S;
struct Manager final : OP_ParameterManager {
  R appendFloat(N p, int32_t) override { return add(p.name, 'f', p.defaultValues[0]); }
  R appendInt(N p, int32_t) override { return add(p.name, 'i', p.defaultValues[0]); }
  R appendXY(N) override NO(R) R appendXYZ(N) override NO(R) R appendUV(N) override NO(R) R appendUVW(N) override NO(R)
  R appendRGB(N) override NO(R) R appendRGBA(N) override NO(R)
  R appendToggle(N p) override { return add(p.name, 't', p.defaultValues[0]); }
  R appendPulse(N p) override { return add(p.name, 'p', 0); }
  R appendString(S) override NO(R) R appendFile(S p) override { return add(p.name, 'F', 0); } R appendFolder(S) override NO(R)
  R appendDAT(S) override NO(R) R appendCHOP(S) override NO(R) R appendTOP(S p) override { return add(p.name, 'T', 0); } R appendObject(S) override NO(R)
  R appendMenu(S p, int32_t n, const char **names, const char **labels) override { int at = -1; for (int i = 0; i < n; ++i) { CHECK(labels[i][0]); if (!strcmp(names[i], p.defaultValue)) at = i; } CHECK(at >= 0); return add(p.name, 'm', at); }
  R appendStringMenu(S, int32_t, const char **, const char **) override NO(R) R appendSOP(S) override NO(R) R appendPython(S) override NO(R)
  R appendOP(S) override NO(R) R appendCOMP(S) override NO(R) R appendMAT(S) override NO(R) R appendPanelCOMP(S) override NO(R)
  R appendHeader(S) override NO(R) R appendMomentary(N) override NO(R) R appendWH(N) override NO(R)
  R appendDynamicStringMenu(S) override NO(R) R appendDynamicMenu(N) override NO(R) R appendXYZW(N) override NO(R)
  R appendFileSave(S) override NO(R) R appendPOP(S) override NO(R)
};
#define NP { printf("unexpected call, line %d\n", __LINE__); exit(1); return 0; }
struct TopInput final : OP_TOPInput {
  TopInput() {} ~TopInput() {}
  OP_SmartRef<OP_TOPDownloadResult> downloadTexture(const OP_TOPInputDownloadOptions &, void *) const override { exit(1); return OP_SmartRef<OP_TOPDownloadResult>(); }
  const OP_CUDAArrayInfo *getCUDAArray(const OP_CUDAAcquireInfo &, void *) const override NP
#define X(n) void *reserved##n() override { return 0; }
  X(0) X(1) X(2) X(3) X(4)
};
static const OP_TOPInput *linked_top;
struct Inputs final : OP_Inputs {
  OP_TimeInfo time;
  int32_t getNumInputs() const override { return 0; }
  const OP_TOPInputOpenGL *getInputTOPOpenGL(int32_t) const override NP const OP_CHOPInput *getInputCHOP(int32_t) const override NP
  const OP_DATInput *getParDAT(const char *) const override NP const OP_TOPInputOpenGL *getParTOPOpenGL(const char *) const override NP
  const OP_CHOPInput *getParCHOP(const char *) const override NP const OP_ObjectInput *getParObject(const char *) const override NP
  double getParDouble(const char *n, int32_t) const override { return par(n).value; }
  bool getParDouble2(const char *, double &, double &) const override NP bool getParDouble3(const char *, double &, double &, double &) const override NP
  bool getParDouble4(const char *, double &, double &, double &, double &) const override NP
  int32_t getParInt(const char *n, int32_t) const override { return (int32_t) par(n).value; }
  bool getParInt2(const char *, int32_t &, int32_t &) const override NP bool getParInt3(const char *, int32_t &, int32_t &, int32_t &) const override NP
  bool getParInt4(const char *, int32_t &, int32_t &, int32_t &, int32_t &) const override NP
  const char *getParString(const char *n) const override { return par(n).text; }
  const char *getParFilePath(const char *n) const override { return par(n).text; }
  bool getRelativeTransform(const char *, const char *, double[4][4]) const override NP void enablePar(const char *, bool) const override {}
  const OP_DATInput *getDAT(const char *) const override NP const OP_TOPInputOpenGL *getTOPOpenGL(const char *) const override NP
  const OP_CHOPInput *getCHOP(const char *) const override NP const OP_ObjectInput *getObject(const char *) const override NP
  void *getTOPDataInCPUMemory(const OP_TOPInputOpenGL *, const OP_TOPInputDownloadOptionsOpenGL *) const override NP
  const OP_SOPInput *getParSOP(const char *) const override NP const OP_SOPInput *getInputSOP(int32_t) const override NP const OP_SOPInput *getSOP(const char *) const override NP
  const OP_DATInput *getInputDAT(int32_t) const override NP PyObject *getParPython(const char *) const override NP
  const OP_TimeInfo *getTimeInfo() const override { return &time; }
  const OP_TOPInput *getTOP(const char *) const override NP const OP_TOPInput *getInputTOP(int32_t) const override NP const OP_TOPInput *getParTOP(const char *n) const override { par(n); return linked_top; }
  const OP_POPInput *getInputPOP(int32_t) const override NP const OP_POPInput *getParPOP(const char *) const override NP
  bool getParRGB(const char *, double &, double &, double &) const override NP bool getParRGBA(const char *, double &, double &, double &, double &) const override NP
  const OP_POPInput *getPOP(const char *) const override NP
};
struct FakeArray { size_t row, rows; unsigned char *data; };
static OP_CUDAArrayInfo made; static FakeArray image; static int inside, begins;
struct Context final : TOP_Context {
  ~Context() {}
  PyObject *createArgumentsTuple(int, void *) override NP PyObject *callPythonCallback(const char *, PyObject *, PyObject *, void *) override NP
  bool beginCUDAOperations(void *) override { CHECK(!inside); inside = 1; ++begins; made.cudaArray = (cudaArray *) &image; return true; }
  void endCUDAOperations(void *) override { CHECK(inside); inside = 0; }
  OP_SmartRef<TOP_Buffer> createOutputBuffer(uint64_t, TOP_BufferFlags, void *) override { exit(1); return OP_SmartRef<TOP_Buffer>(); }
  void returnBuffer(OP_SmartRef<TOP_Buffer> *) override {} int getCUDADeviceIndex(void *) override { return 0; }
#define V(n) void *reservedFunc##n() override { return 0; }
  V(0) V(1) V(2) V(3) V(4) V(5) V(6) V(7) V(8) V(9) V(10) V(11) V(12) V(13) V(14)
#define W(n) void reserved##n() override {}
  W(1) W(2) W(3) W(4) W(5) W(6) W(7) W(8) W(9)
};
struct Output final : TOP_Output {
  ~Output() {}
  void uploadBuffer(OP_SmartRef<TOP_Buffer> *, const TOP_UploadInfo &, void *) override { exit(1); }
  const OP_CUDAArrayInfo *createCUDAArray(const TOP_CUDAOutputInfo &i, void *) override {
    CHECK(!inside && i.textureDesc.texDim == OP_TexDim::e2D);
    made.textureDesc = i.textureDesc; made.cudaArray = nullptr; free(image.data);
    image.row = i.textureDesc.width * (i.textureDesc.pixelFormat == OP_PixelFormat::BGRA8Fixed ? 4 : 8); image.rows = i.textureDesc.height;
    image.data = (unsigned char *) calloc(image.row, image.rows); return &made; }
  void getSuggestedOutputDesc(OP_TextureDesc *, void *) override {}
  W(1) W(2) W(3) W(4) W(5) W(6) W(7) W(8) W(9)
};
struct Enable final : OP_ParEnableState { void setEnableState(const char *n, bool, OP_ParmIndexFlags) override { par(n); } };
class TOP_CPlusPlus { public: static void versions(TOP_PluginInfo *i, int v) { const_cast<int32_t &>(i->MinAPIVersion) = v; const_cast<int32_t &>(i->MaxAPIVersion) = v; } };

class CHOP_CPlusPlus { public: static void versions(CHOP_PluginInfo *i, int v) { const_cast<int32_t &>(i->MinAPIVersion) = v; const_cast<int32_t &>(i->MaxAPIVersion) = v; } };

extern "C" int main(int argc, char **argv) {
  void *dll = LoadLibraryA(argv[1]); if (!dll) { printf("LoadLibrary error %u\n", GetLastError()); return 1; }
  auto fill = (FILLTOPPLUGININFO) GetProcAddress(dll, "FillTOPPluginInfo"); auto make = (CREATETOPINSTANCE) GetProcAddress(dll, "CreateTOPInstance"); auto kill = (DESTROYTOPINSTANCE) GetProcAddress(dll, "DestroyTOPInstance");
  CHECK(fill && make && kill);
  static TOP_PluginInfo info; static Str s[8]; auto &c = info.customOPInfo;
  c.opType = &s[0]; c.opLabel = &s[1]; c.opIcon = &s[2]; c.authorName = &s[3]; c.authorEmail = &s[4]; c.pythonVersion = &s[5]; c.opHelpURL = &s[6];
  TOP_CPlusPlus::versions(&info, TOPCPlusPlusAPIVersion); fill(&info);
  printf("operator %s, label '%s', icon %s, API %d.%d, mode %d\n", s[0].s, s[1].s, s[2].s, info.getAPIVersion() & 0xffff, info.getAPIVersion() >> 16, (int) info.executeMode);
  CHECK(good_name(s[0].s) && strlen(s[2].s) == 3 && info.getAPIVersion() == TOPCPlusPlusAPIVersion);
  static Context context; static Output output; static Inputs inputs; static Manager manager; static Enable enable; static OP_NodeInfo *node = (OP_NodeInfo *) calloc(1, 512);
  memset(&inputs.time, 0, sizeof inputs.time); inputs.time.rate = 60; inputs.time.frame = 1; inputs.time.deltaFrames = 1;
  node->opId = 77; TOP_CPlusPlusBase *top = make(node, &context); top->setupParameters(&manager, nullptr); printf("%d parameters\n", npars);
  Str error, warning, popup; int frames = 0, last = -1, bad = 0;
  auto cook = [&] { TOP_GeneralInfo g; memset(&g, 0, sizeof g); top->getGeneralInfo(&g, &inputs, nullptr); CHECK(g.cookEveryFrameIfAsked); top->setParameterEnableStates(&inputs, &enable, nullptr); top->execute(&output, &inputs, nullptr); error.s[0] = warning.s[0] = 0; top->getErrorString(&error, nullptr); top->getWarningString(&warning, nullptr); inputs.time.frame += 1; };
  auto channel = [&](const char *want) { float v = -1; for (int i = 0; i < top->getNumInfoCHOPChans(nullptr); ++i) { Str n; OP_InfoCHOPChan ch; ch.name = &n; top->getInfoCHOPChan(i, &ch, nullptr); if (!strcmp(n.s, want)) v = ch.value; } return v; };
  cook(); CHECK(made.textureDesc.width == 8 && !error.s[0]);
  par("File").text = strcmp(argv[2], "unicode") ? argv[2] : "New folder/TD_C++ Ünï #1.mov"; par("Waitforframe").value = 1;
  for (int i = 0; i < 12; ++i) {
    cook(); if (error.s[0]) { printf("cook %d error: %s\n", i, error.s); if (i > 2) return 1; continue; }
    if (made.textureDesc.width == 8) continue;
    int f = (int) channel("index"), marker = -1;
    // The test movie marks its frame number as a bright block in the top rows.
    const unsigned short *top_row = (const unsigned short *) (image.data + (image.rows - 9) * image.row);
    for (int x = 8; x < (int) made.textureDesc.width; x += 16) if (top_row[x * 4 + 1] > 40000) { marker = x / 16; break; }
    if (marker != f) ++bad; if (last >= 0 && f != (last + 1) % (int) channel("length")) ++bad; last = f; ++frames;
  }
  top->getInfoPopupString(&popup, nullptr); printf("%s\nwarning: %s\n%d pictures checked, %d wrong, gpu_direct %g\n", popup.s, warning.s, frames, bad, channel("gpu_direct"));
  CHECK(frames >= 9 && !bad);
  for (int i = 0; i < npars; ++i) if (pars[i].kind == 'p') top->pulsePressed(pars[i].name, nullptr);
  cook(); CHECK(!error.s[0]);
  if (argc > 3) {
    // The CHOP, linked to that TOP, on a movie whose samples count upwards.
    void *cd = LoadLibraryA(argv[3]); if (!cd) { printf("LoadLibrary error %u\n", GetLastError()); return 1; }
    auto cfill = (FILLCHOPPLUGININFO) GetProcAddress(cd, "FillCHOPPluginInfo"); auto cmake = (CREATECHOPINSTANCE) GetProcAddress(cd, "CreateCHOPInstance"); auto ckill = (DESTROYCHOPINSTANCE) GetProcAddress(cd, "DestroyCHOPInstance"); CHECK(cfill && cmake && ckill);
    CHOP_PluginInfo &ci = *(CHOP_PluginInfo *) calloc(1, sizeof(CHOP_PluginInfo)); ci.customOPInfo = info.customOPInfo; CHOP_CPlusPlus::versions(&ci, CHOPCPlusPlusAPIVersion); cfill(&ci);
    printf("operator %s, label '%s', icon %s, API %d.%d\n", s[0].s, s[1].s, s[2].s, ci.getAPIVersion() & 0xffff, ci.getAPIVersion() >> 16); CHECK(good_name(s[0].s) && strlen(s[2].s) == 3);
    CHOP_CPlusPlusBase *chop = cmake(node); node_now = 1; chop->setupParameters(&manager, nullptr); printf("%d parameters\n", npars);
    static float data[2][4096]; float *ch[2] = {data[0], data[1]}; const char *names[2] = {"chan1", "chan2"};
    CHOP_OutputInfo oi;
    auto listen = [&] { CHOP_GeneralInfo g; memset(&g, 0, sizeof g); chop->getGeneralInfo(&g, &inputs, nullptr); CHECK(g.timeslice && g.cookEveryFrameIfAsked); memset(&oi, 0, sizeof oi); CHECK(chop->getOutputInfo(&oi, &inputs, nullptr)); CHECK(oi.numChannels == 2 && oi.sampleRate == 48000); Str n; chop->getChannelName(1, &n, &inputs, nullptr); CHECK(!strcmp(n.s, "chan2")); CHOP_Output o(2, 800, 48000, 0, ch, names); chop->execute(&o, &inputs, nullptr); error.s[0] = warning.s[0] = 0; chop->getErrorString(&error, nullptr); chop->getWarningString(&warning, nullptr); };
    listen(); CHECK(error.s[0]); printf("unlinked: %s\n", error.s);
    static TopInput ti; static OP_CustomOPInstance<TOP_CPlusPlusBase> other; other.instance = top; other.opType = "Somethingelse"; ti.customOP = &other; ti.opId = 5; linked_top = &ti; listen(); CHECK(error.s[0]); printf("wrong TOP: %s\n", error.s);
    // Half the run linked as a custom operator, half as if in a CPlusPlus TOP.
    other.opType = "Az10moviein"; node_now = 0; par("File").text = argv[4]; int good = 0, total = 0; float before = 0;
    for (int i = 0; i < 200; ++i) { node_now = 0; cook(); CHECK(!error.s[0]); node_now = 1; if (i == 100) ti.customOP = nullptr, ti.opId = 77; listen(); CHECK(!error.s[0]); if (i < 5) { before = data[0][799]; continue; }
      for (int k = 0; k < 800; ++k) { float d = (data[0][k] - before) * 8388608.f; before = data[0][k]; ++total; good += d > 3.9f && d < 4.1f; } }
    chop->getInfoPopupString(&popup, nullptr); printf("%s\nwarning: %s\n%d of %d samples follow on from the one before (each loop breaks one)\n", popup.s, warning.s, good, total); CHECK(total - good <= 2 && !warning.s[0]);
    // Deleting the TOP first must leave the CHOP quiet, not broken.
    kill(top, &context); listen(); CHECK(error.s[0]); linked_top = nullptr; listen(); CHECK(data[0][5] == 0); ckill(chop);
  } else kill(top, &context);
  puts("HOST PASSED"); return 0;
}
