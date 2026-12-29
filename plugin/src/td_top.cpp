// SPDX-License-Identifier: MIT
// The TouchDesigner operator. It only passes parameters and textures between
// TouchDesigner and the playback engine in movie.h.
#include "TOP_CPlusPlusBase.h"
#include "movie.h"

using namespace TD;

namespace {

const char *kPlay = "AZ10";
const char *kImage = "Image";

class Az10MovieIn final : public TOP_CPlusPlusBase {
public:
    Az10MovieIn(const OP_NodeInfo *node, TOP_Context *context)
        : node_(node), context_(context), movie_(az_movie_create()), next_(first_) { first_ = this; }
    ~Az10MovieIn() override {
        for (Az10MovieIn **p = &first_; *p; p = &(*p)->next_)
            if (*p == this) { *p = next_; break; }
        az_movie_destroy(movie_);
    }

    // Operators are made, cooked and deleted on TouchDesigner's main thread.
    static Az10MovieIn *find(uint32_t op_id) {
        for (Az10MovieIn *p = first_; p; p = p->next_) if (p->node_ && p->node_->opId == op_id) return p;
        return nullptr;
    }

    void getGeneralInfo(TOP_GeneralInfo *info, const OP_Inputs *, void *) override {
        info->cookEveryFrameIfAsked = true;
    }

    void execute(TOP_Output *output, const OP_Inputs *inputs, void *) override {
        az_params p{};
        p.file = inputs->getParFilePath("File");
        p.cuda_device = context_->getCUDADeviceIndex(nullptr);
        p.mode = inputs->getParInt("Playmode");
        p.play = inputs->getParInt("Play");
        p.speed = inputs->getParDouble("Speed");
        p.cue = inputs->getParInt("Cue");
        p.cue_frame = inputs->getParDouble("Cuepoint");
        p.index = inputs->getParDouble("Index");
        p.loop = inputs->getParInt("Loop");
        p.format = inputs->getParInt("Pixelformat");
        p.premultiply = inputs->getParInt("Premultiply");
        p.flip = !inputs->getParInt("Flipvertical");
        p.lookahead = inputs->getParInt("Readahead");
        p.wait = inputs->getParInt("Waitforframe");
        p.log = inputs->getParInt("Performancelog");
        if (const OP_TimeInfo *t = inputs->getTimeInfo()) {
            p.delta_frames = t->deltaFrames;
            p.rate = t->rate;
            p.timeline_frame = t->frame;
        }

        az_output o{};
        az_movie_update(movie_, &p, &o);

        TOP_CUDAOutputInfo info;
        info.textureDesc.width = o.width;
        info.textureDesc.height = o.height;
        info.textureDesc.aspectX = o.aspect_x;
        info.textureDesc.aspectY = o.aspect_y;
        info.textureDesc.texDim = OP_TexDim::e2D;
        info.textureDesc.pixelFormat = o.format == AZ_FMT_BGRA8     ? OP_PixelFormat::BGRA8Fixed
                                       : o.format == AZ_FMT_RGBA16F ? OP_PixelFormat::RGBA16Float
                                                                    : OP_PixelFormat::RGBA16Fixed;
        const OP_CUDAArrayInfo *array = output->createCUDAArray(info, nullptr);
        if (!array) return;
        if (!context_->beginCUDAOperations(nullptr)) return;
        az_movie_copy(movie_, array->cudaArray);
        context_->endCUDAOperations(nullptr);
    }

    void setupParameters(OP_ParameterManager *m, void *) override {
        file(m, "File", "File", "The AZ10 .mov to play.");
        pulse(m, "Reload", "Reload", "Opens the file again, for example after replacing it on disk.");
        const char *modes[] = {"sequential", "timeline", "index"};
        const char *mode_labels[] = {"Sequential", "Locked to Timeline", "Specify Index"};
        menu(m, "Playmode", "Play Mode", kPlay, "sequential", 3, modes, mode_labels, true,
             "Sequential plays by itself. Locked to Timeline follows the timeline. Specify Index shows the frame in Index.");
        toggle(m, "Play", "Play", kPlay, true, "Runs or holds playback.");
        number(m, "Speed", "Speed", 1, -2, 2, "1 is normal speed. Negative plays backwards.");
        toggle(m, "Cue", "Cue", kPlay, false, "Holds playback on the Cue Point.");
        pulse(m, "Cuepulse", "Cue Pulse", "Jumps to the Cue Point and keeps playing.");
        number(m, "Cuepoint", "Cue Point (Frames)", 0, 0, 1000, "First frame is 0. Also the start frame when locked to the timeline.");
        number(m, "Index", "Index (Frames)", 0, 0, 1000, "Frame to show when Play Mode is Specify Index. First frame is 0.");
        toggle(m, "Loop", "Loop", kPlay, true, "On: starts again at the end. Off: holds the last frame.");

        const char *formats[] = {"rgba16fixed", "rgba16float", "rgba8fixed"};
        const char *format_labels[] = {"16-bit fixed (RGBA)", "16-bit float (RGBA)", "8-bit fixed (RGBA)"};
        menu(m, "Pixelformat", "Pixel Format", kImage, "rgba16fixed", 3, formats, format_labels, false,
             "16-bit fixed keeps all 10 bits. 16-bit float also keeps values above white. 8-bit uses half the memory.");
        toggle(m, "Premultiply", "Premultiply Alpha", kImage, true,
               "AZ10 stores straight alpha. TouchDesigner's compositing expects premultiplied.");
        toggle(m, "Flipvertical", "Flip Vertical", kImage, false, "Turns the picture upside down.");
        OP_NumericParameter n("Readahead");
        n.label = "Read Ahead (Frames)";
        n.page = kImage;
        n.help = "Frames decoded in advance. Each uses one full picture of GPU memory. Raise it if frames arrive late.";
        n.defaultValues[0] = 3;
        n.minValues[0] = n.minSliders[0] = 1;
        n.maxValues[0] = n.maxSliders[0] = 16;
        n.clampMins[0] = n.clampMaxes[0] = true;
        n.section = true;
        m->appendInt(n);
        toggle(m, "Waitforframe", "Wait for Frame", kImage, false,
               "Pauses TouchDesigner until the exact frame is ready. For rendering to disk, not for live shows.");
        toggle(m, "Performancelog", "Performance Log", kImage, false,
               "Writes one line of timing a second to az10-performance.csv beside the plugin, to find the cause of a stutter.");
    }

    void setParameterEnableStates(const OP_Inputs *inputs, OP_ParEnableState *state, void *) override {
        const int mode = inputs->getParInt("Playmode");
        state->setEnableState("Play", mode == AZ_MODE_SEQUENTIAL);
        state->setEnableState("Cue", mode == AZ_MODE_SEQUENTIAL);
        state->setEnableState("Cuepulse", mode == AZ_MODE_SEQUENTIAL);
        state->setEnableState("Speed", mode != AZ_MODE_INDEX);
        state->setEnableState("Cuepoint", mode != AZ_MODE_INDEX);
        state->setEnableState("Index", mode == AZ_MODE_INDEX);
    }

    void pulsePressed(const char *name, void *) override {
        if (!strcmp(name, "Reload")) az_movie_reload(movie_);
        if (!strcmp(name, "Cuepulse")) az_movie_cue_pulse(movie_);
    }

    int32_t getNumInfoCHOPChans(void *) override { return 19; }

    void getInfoCHOPChan(int32_t i, OP_InfoCHOPChan *chan, void *) override {
        if (i == 0) az_movie_get_info(movie_, &info_);
        const struct { const char *name; double value; } all[] = {
            {"open", info_.open},           {"index", info_.frame},          {"length", info_.length},
            {"sample_rate", info_.rate},    {"width", info_.width},          {"height", info_.height},
            {"alpha", info_.alpha},         {"loops", info_.loops},          {"frames_ready_ahead", info_.ready_ahead},
            {"late_frames", info_.dropped}, {"decode_ms", info_.decode_ms},  {"gpu_direct", info_.gpu_direct},
            {"az10_version", info_.version}, {"late_10s", info_.recent_late}, {"td_skipped_10s", info_.td_skipped},
            {"td_skipped", info_.td_skipped_total}, {"longest_gap_ms", info_.longest_gap}, {"node_ms", info_.node_ms},
            {"least_ahead", info_.least_ahead}};
        if (i < 0 || i >= 19) return;
        chan->name->setString(all[i].name);
        chan->value = float(all[i].value);
    }

    void getErrorString(OP_String *s, void *) override {
        if (*az_movie_error(movie_)) s->setString(az_movie_error(movie_));
    }
    void getWarningString(OP_String *s, void *) override {
        if (*az_movie_warning(movie_)) s->setString(az_movie_warning(movie_));
    }
    void getInfoPopupString(OP_String *s, void *) override { s->setString(az_movie_summary(movie_)); }

    void clock(az_clock *out) const { az_movie_get_clock(movie_, out); }

private:
    static void file(OP_ParameterManager *m, const char *name, const char *label, const char *help) {
        OP_StringParameter p(name);
        p.label = label;
        p.page = kPlay;
        p.help = help;
        m->appendFile(p);
    }
    static void pulse(OP_ParameterManager *m, const char *name, const char *label, const char *help) {
        OP_NumericParameter p(name);
        p.label = label;
        p.page = kPlay;
        p.help = help;
        m->appendPulse(p);
    }
    static void toggle(OP_ParameterManager *m, const char *name, const char *label, const char *page, bool on, const char *help) {
        OP_NumericParameter p(name);
        p.label = label;
        p.page = page;
        p.help = help;
        p.defaultValues[0] = on;
        m->appendToggle(p);
    }
    static void number(OP_ParameterManager *m, const char *name, const char *label, double value, double low, double high,
                       const char *help) {
        OP_NumericParameter p(name);
        p.label = label;
        p.page = kPlay;
        p.help = help;
        p.defaultValues[0] = value;
        p.minSliders[0] = low;
        p.maxSliders[0] = high;
        m->appendFloat(p);
    }
    static void menu(OP_ParameterManager *m, const char *name, const char *label, const char *page, const char *value, int n,
                     const char **names, const char **labels, bool section, const char *help) {
        OP_StringParameter p(name);
        p.label = label;
        p.page = page;
        p.help = help;
        p.section = section;
        p.defaultValue = value;
        m->appendMenu(p, n, names, labels);
    }

    static Az10MovieIn *first_;
    const OP_NodeInfo *node_;
    TOP_Context *context_;
    az_movie *movie_;
    Az10MovieIn *next_;
    az_info info_{};
};

Az10MovieIn *Az10MovieIn::first_ = nullptr;

}  // namespace

extern "C" {

DLLEXPORT void FillTOPPluginInfo(TOP_PluginInfo *info) {
    if (!info->setAPIVersion(TOPCPlusPlusAPIVersion)) return;
    info->executeMode = TOP_ExecuteMode::CUDA;
    info->customOPInfo.opType->setString("Az10moviein");
    info->customOPInfo.opLabel->setString("AZ10 Movie In");
    info->customOPInfo.opIcon->setString("AZT");
    info->customOPInfo.authorName->setString("Azimuth");
    info->customOPInfo.authorEmail->setString("");
    info->customOPInfo.majorVersion = 1;
    info->customOPInfo.minorVersion = 3;
    info->customOPInfo.minInputs = 0;
    info->customOPInfo.maxInputs = 0;
}

DLLEXPORT TOP_CPlusPlusBase *CreateTOPInstance(const OP_NodeInfo *node, TOP_Context *context) {
    return new Az10MovieIn(node, context);
}

DLLEXPORT void DestroyTOPInstance(TOP_CPlusPlusBase *instance, TOP_Context *) {
    delete static_cast<Az10MovieIn *>(instance);
}

// For the AZ10 Audio In CHOP. See clock.h.
DLLEXPORT int AZ10GetClock(void *top, az_clock *out) {
    if (!top || !out) return 0;
    static_cast<Az10MovieIn *>(static_cast<TOP_CPlusPlusBase *>(top))->clock(out);
    return 1;
}

DLLEXPORT int AZ10GetClockById(uint32_t op_id, az_clock *out) {
    Az10MovieIn *top = Az10MovieIn::find(op_id);
    if (!top || !out) return 0;
    top->clock(out);
    return 1;
}

}
