// SPDX-License-Identifier: MIT
// The AZ10 Audio In CHOP. It only passes parameters and samples between
// TouchDesigner and audio.h.
#include "CHOP_CPlusPlusBase.h"
#include "audio.h"

using namespace TD;

namespace {

const char *kPage = "AZ10";

class Az10AudioIn final : public CHOP_CPlusPlusBase {
public:
    Az10AudioIn() : audio_(az_audio_create()) {}
    ~Az10AudioIn() override { az_audio_destroy(audio_); }

    void getGeneralInfo(CHOP_GeneralInfo *info, const OP_Inputs *, void *) override {
        info->cookEveryFrameIfAsked = true;
        info->timeslice = true;
    }

    bool getOutputInfo(CHOP_OutputInfo *info, const OP_Inputs *inputs, void *) override {
        static const int rates[] = {44100, 48000, 96000, 0};
        problem_ = nullptr;
        az_audio_params p{};
        p.track = inputs->getParInt("Track") - 1;
        p.volume = inputs->getParDouble("Volume");
        p.offset = inputs->getParDouble("Offset") / 1000;
        const int rate = inputs->getParInt("Outputrate");
        p.output_rate = rates[rate < 0 || rate > 3 ? 1 : rate];

        // Asking for the TOP also cooks it, so its playhead is this frame's.
        az_clock clock;
        bool linked = false;
        const OP_TOPInput *top = inputs->getParTOP("Top");
        if (!top) problem_ = "Set AZ10 Movie In to the TOP that plays the movie.";
        else if (top->customOP && top->customOP->instance && top->customOP->opType &&
                 !strcmp(top->customOP->opType, "Az10moviein")) {
            linked = az_audio_read_clock(top->customOP->instance, &clock);
            if (!linked) problem_ = "Update AZ10MovieInTOP.dll. The installed one is too old for sound.";
        } else {
            // The plugin may be running inside a CPlusPlus TOP.
            const int found = az_audio_read_clock_by_id(top->opId, &clock);
            linked = found > 0;
            if (found < 0) problem_ = "Update AZ10MovieInTOP.dll. The installed one is too old for sound.";
            if (!found) problem_ = "The TOP in AZ10 Movie In is not an AZ10 Movie In TOP.";
        }

        int channels = 2;
        double samples = 48000;
        az_audio_prepare(audio_, linked ? &clock : nullptr, &p, &channels, &samples);
        info->numChannels = channels;
        info->sampleRate = float(samples);
        return true;
    }

    void getChannelName(int32_t index, OP_String *name, const OP_Inputs *, void *) override {
        char text[16] = "chan";
        int n = 4, v = index + 1, digits = 1;
        for (int t = v; t >= 10; t /= 10) ++digits;
        for (int i = digits - 1; i >= 0; --i, v /= 10) text[n + i] = char('0' + v % 10);
        text[n + digits] = 0;
        name->setString(text);
    }

    void execute(CHOP_Output *output, const OP_Inputs *, void *) override {
        az_audio_render(audio_, output->channels, output->numChannels, output->numSamples);
    }

    void setupParameters(OP_ParameterManager *m, void *) override {
        OP_StringParameter top("Top");
        top.label = "AZ10 Movie In";
        top.page = kPage;
        top.help = "The AZ10 Movie In TOP to follow. The sound comes from its movie and stays with its picture.";
        m->appendTOP(top);

        OP_NumericParameter track("Track");
        track.label = "Audio Track";
        track.page = kPage;
        track.help = "Which audio track of the movie to play. The first is 1.";
        track.defaultValues[0] = track.minValues[0] = track.minSliders[0] = 1;
        track.clampMins[0] = true;
        track.maxValues[0] = 64;
        track.maxSliders[0] = 8;
        m->appendInt(track);

        OP_NumericParameter volume("Volume");
        volume.label = "Volume";
        volume.page = kPage;
        volume.help = "1 is the recorded level. Changes are smoothed.";
        volume.defaultValues[0] = 1;
        volume.clampMins[0] = true;
        volume.maxValues[0] = 10;
        m->appendFloat(volume);

        OP_NumericParameter offset("Offset");
        offset.label = "Audio Offset (ms)";
        offset.page = kPage;
        offset.help = "Positive plays the sound later, negative earlier. Use it to match the delay of your screens or speakers.";
        offset.minValues[0] = -10000;
        offset.maxValues[0] = 10000;
        offset.minSliders[0] = -200;
        offset.maxSliders[0] = 200;
        m->appendFloat(offset);

        const char *names[] = {"44100", "48000", "96000", "file"};
        const char *labels[] = {"44100 Hz", "48000 Hz", "96000 Hz", "Same as Movie"};
        OP_StringParameter rate("Outputrate");
        rate.label = "Sample Rate";
        rate.page = kPage;
        rate.help = "A fixed rate stays the same when the movie changes. Movies at that rate pass through untouched.";
        rate.defaultValue = "48000";
        m->appendMenu(rate, 4, names, labels);
    }

    int32_t getNumInfoCHOPChans(void *) override { return 9; }

    void getInfoCHOPChan(int32_t i, OP_InfoCHOPChan *chan, void *) override {
        if (i == 0) az_audio_get_info(audio_, &info_);
        const struct { const char *name; double value; } all[] = {
            {"open", info_.open},         {"playing", info_.playing},   {"file_channels", info_.channels},
            {"file_rate", info_.rate},    {"tracks", info_.tracks},     {"position", info_.position},
            {"drift_ms", info_.drift_ms}, {"missed", info_.missed},     {"realigned", info_.realigned}};
        if (i < 0 || i >= 9) return;
        chan->name->setString(all[i].name);
        chan->value = float(all[i].value);
    }

    void getInfoPopupString(OP_String *s, void *) override { s->setString(az_audio_summary(audio_)); }
    void getWarningString(OP_String *s, void *) override {
        if (*az_audio_warning(audio_)) s->setString(az_audio_warning(audio_));
    }
    void getErrorString(OP_String *s, void *) override {
        if (problem_) s->setString(problem_);
        else if (*az_audio_error(audio_)) s->setString(az_audio_error(audio_));
    }

private:
    az_audio *audio_;
    az_audio_info info_{};
    const char *problem_ = nullptr;
};

}  // namespace

extern "C" {

DLLEXPORT void FillCHOPPluginInfo(CHOP_PluginInfo *info) {
    if (!info->setAPIVersion(CHOPCPlusPlusAPIVersion)) return;
    info->customOPInfo.opType->setString("Az10audioin");
    info->customOPInfo.opLabel->setString("AZ10 Audio In");
    info->customOPInfo.opIcon->setString("AZA");
    info->customOPInfo.authorName->setString("Azimuth");
    info->customOPInfo.authorEmail->setString("");
    info->customOPInfo.majorVersion = 1;
    info->customOPInfo.minorVersion = 0;
    info->customOPInfo.minInputs = 0;
    info->customOPInfo.maxInputs = 0;
}

DLLEXPORT CHOP_CPlusPlusBase *CreateCHOPInstance(const OP_NodeInfo *) { return new Az10AudioIn; }

DLLEXPORT void DestroyCHOPInstance(CHOP_CPlusPlusBase *instance) { delete static_cast<Az10AudioIn *>(instance); }

}
