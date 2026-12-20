// Haar's editor (screens/plugins.md 7.4k). A drone's face should show what a long note
// is doing: the sea at dusk with fog coming in, and the note's six strings as wires
// strung across it. Each wire swings in as many loops as its pitch has half cycles of
// the root, as far as it is loud right now, and slips against the others at the rate
// its beat does, so the beating heard is seen. The texture falls or drifts through the
// same air. Under it, the strings, texture, movement, tone, envelope and space.

#include "ui/strip/HaarEditor.h"

#include "core/NoteNames.h"
#include "plugins/Haar.h"
#include "ui/NorthlightLookAndFeel.h"
#include "ui/strip/PresetBar.h"
#include "ui/strip/StripStyle.h"
#include "ui/strip/SynthParts.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <utility>
#include <vector>

namespace northlight::ui::strip
{

namespace
{
namespace ha = plugins::haar;

constexpr float twoPi = juce::MathConstants<float>::twoPi;

struct Hues
{
    juce::Colour strings, texture, movement, tone, envelope, space;
    explicit Hues(const Theme& t)
        : strings(paletteColour(t, "Overcast")), texture(paletteColour(t, "Sea grass")),
          movement(paletteColour(t, "Lichen")), tone(paletteColour(t, "Straw")),
          envelope(paletteColour(t, "Thrift")), space(paletteColour(t, "Loch"))
    {
    }
};

// A number in 0..1 that is always the same for the same i (a drop's or a speck's place).
float scatter(int i, float by)
{
    return std::fmod(static_cast<float>(i) * by + 0.137f, 1.0f);
}

// ----- the sea ------------------------------------------------------------------------------------

class SeaDisplay final : public juce::Component, public juce::SettableTooltipClient
{
public:
    SeaDisplay(ModuleCard& card, const Hues& hues)
        : card_(card), hues_(hues), tuning_(card.theme(), hues.strings), octave_(card.theme(), hues.strings)
    {
        setComponentID("sea");
        setTooltip("Drag across for the beating, up and down for the strings over the root");
        setMouseCursor(juce::MouseCursor::CrosshairCursor);
        tuning_.setComponentID("tuning");
        tuning_.setChoices(card.info(ha::tuning));
        tuning_.setTooltip("Tuning: the intervals over the root");
        tuning_.onChoose = [this](int i) { choose(ha::tuning, static_cast<float>(i)); };
        octave_.setComponentID("octave");
        octave_.choices = {"-3 oct", "-2 oct", "-1 oct", "0 oct", "+1 oct", "+2 oct"};
        octave_.setTooltip("Octave");
        octave_.onChoose = [this](int i) { choose(ha::octave, static_cast<float>(i - 3)); };
        addAndMakeVisible(tuning_);
        addAndMakeVisible(octave_);
        follow();
    }

    // The chips take the parameters' values.
    void follow()
    {
        tuning_.selected =
            juce::jlimit(0, ha::tuningCount - 1, static_cast<int>(std::lround(card_.param(ha::tuning))));
        octave_.selected = juce::jlimit(0, 5, static_cast<int>(std::lround(card_.param(ha::octave))) + 3);
        strings_ = ha::strings(card_.param(ha::tuning));
        // Low strings at the bottom; those of one pitch keep their order.
        for (size_t i = 0; i < order_.size(); ++i)
            order_[i] = i;
        std::stable_sort(order_.begin(),
                         order_.end(),
                         [this](size_t a, size_t b) { return strings_[a].ratio() < strings_[b].ratio(); });
        repaint();
    }

    // What sounds now; true when it has moved enough to be worth drawing.
    bool setActivity(const ha::Activity& a)
    {
        bool moved = false;
        for (size_t i = 0; i < level_.size(); ++i)
        {
            const float now = a.level[i].load(std::memory_order_relaxed);
            moved = moved || std::abs(now - level_[i]) > 0.004f;
            level_[i] = now;
        }
        const float texture = a.texture.load(std::memory_order_relaxed);
        moved = moved || std::abs(texture - texture_) > 0.004f;
        texture_ = texture;
        const int note = a.note.load(std::memory_order_relaxed);
        moved = moved || note != note_;
        note_ = note;
        return moved;
    }
    bool sounding() const noexcept { return note_ >= 0; }
    void advance(float seconds)
    {
        time_ += seconds;
        // Each string's slip against the root's pitch, in cycles: its own beat.
        for (size_t i = 0; i < slip_.size(); ++i)
            slip_[i] = std::fmod(slip_[i] + seconds * strings_[i].beatOffset * card_.param(ha::beat), 1.0f);
    }

    void resized() override
    {
        auto row = getLocalBounds().reduced(8).removeFromTop(16);
        octave_.setBounds(row.removeFromRight(octave_.preferredWidth()));
        row.removeFromRight(card_.theme().spacing.xs);
        tuning_.setBounds(row.removeFromRight(tuning_.preferredWidth()));
    }

    void paint(juce::Graphics& g) override
    {
        const auto& theme = card_.theme();
        const auto b = getLocalBounds().toFloat();
        drawScreen(g, theme, b);
        {
            juce::Graphics::ScopedSaveState save(g);
            juce::Path clip;
            clip.addRoundedRectangle(b.reduced(1.0f), theme.radius.sm);
            g.reduceClipRegion(clip);
            paintSea(g, b);
            paintFog(g, b);
            paintTexture(g, b);
            paintWires(g, b);
        }
        drawWellFrame(g, theme, b);
        paintReadouts(g, b);
    }

    void mouseDown(const juce::MouseEvent&) override
    {
        start_ = {std::sqrt(card_.param(ha::beat) / maxBeat), card_.param(ha::balance)};
        card_.beginGesture("Strings");
    }
    void mouseDrag(const juce::MouseEvent& e) override
    {
        // Finer near none, where the slow beats are.
        const float across =
            juce::jlimit(0.0f, 1.0f, start_.x + static_cast<float>(e.getDistanceFromDragStartX()) / 400.0f);
        card_.setParam(ha::beat, maxBeat * across * across);
        card_.setParam(ha::balance,
                       juce::jlimit(0.0f,
                                    100.0f,
                                    start_.y - 100.0f * static_cast<float>(e.getDistanceFromDragStartY()) /
                                                   static_cast<float>(getHeight())));
        repaint();
    }
    void mouseUp(const juce::MouseEvent&) override { card_.endGesture(); }

private:
    static constexpr float maxBeat = 8.0f;

    void choose(int parameter, float value)
    {
        card_.beginGesture(card_.info(parameter).name);
        card_.setParam(parameter, value);
        card_.endGesture();
        follow();
    }

    static float horizon(juce::Rectangle<float> b) { return b.getY() + 0.7f * b.getHeight(); }

    void paintSea(juce::Graphics& g, juce::Rectangle<float> b) const
    {
        const auto& c = card_.theme().colours;
        const float line = horizon(b);
        const auto light = hues_.strings.interpolatedWith(hues_.tone, 0.35f);
        g.setGradientFill(juce::ColourGradient(
            c.canvas.darker(0.4f), 0.0f, b.getY(), light.withAlpha(0.22f), 0.0f, line, false));
        g.fillRect(b.withBottom(line));
        g.setGradientFill(juce::ColourGradient(
            hues_.space.withAlpha(0.16f), 0.0f, line, c.canvas.darker(0.5f), 0.0f, b.getBottom(), false));
        g.fillRect(b.withTop(line));
        // Skerries: two low rocks and a farther, fainter one.
        const auto rock = [&](float x, float w, float h, juce::Colour colour)
        {
            const float left = b.getX() + x * b.getWidth(), wide = w * b.getWidth(), tall = h * b.getHeight();
            juce::Path p;
            p.startNewSubPath(left, line + 1.0f);
            p.cubicTo(left + 0.12f * wide,
                      line - 0.5f * tall,
                      left + 0.22f * wide,
                      line - tall,
                      left + 0.38f * wide,
                      line - 0.92f * tall);
            p.cubicTo(left + 0.5f * wide,
                      line - 0.8f * tall,
                      left + 0.55f * wide,
                      line - 0.42f * tall,
                      left + 0.68f * wide,
                      line - 0.45f * tall);
            p.cubicTo(left + 0.82f * wide,
                      line - 0.45f * tall,
                      left + 0.9f * wide,
                      line - 0.1f * tall,
                      left + wide,
                      line + 1.0f);
            p.closeSubPath();
            g.setColour(colour);
            g.fillPath(p);
        };
        rock(0.56f, 0.2f, 0.09f, c.surface2);
        rock(0.08f, 0.17f, 0.17f, c.canvas.darker(0.3f));
        rock(0.8f, 0.13f, 0.12f, c.canvas.darker(0.3f));
        g.setColour(light.withAlpha(0.35f));
        g.fillRect(b.getX(), line, b.getWidth(), 1.0f);
        // Swell on the water: short strokes of light, longer and wider apart nearer.
        for (int i = 0; i < 26; ++i)
        {
            const float depth = scatter(i, 0.6180339f);
            const float y = line + 4.0f + depth * depth * (b.getBottom() - line - 6.0f);
            const float x =
                b.getX() + scatter(i, 0.4142135f) * b.getWidth() + 5.0f * std::sin(0.3f * time_ + 1.7f * i);
            g.setColour(light.withAlpha(0.1f + 0.06f * std::sin(0.5f * time_ + 2.3f * i)));
            g.fillRect(x, y, 10.0f + 26.0f * depth, 1.0f);
        }
    }

    // The haar itself: banks lying along the horizon, thicker with more reverb.
    void paintFog(juce::Graphics& g, juce::Rectangle<float> b) const
    {
        const float thick = 0.1f + 0.16f * card_.param(ha::mix) * 0.01f;
        for (int i = 0; i < 5; ++i)
        {
            const float n = static_cast<float>(i);
            const float cx =
                b.getX() + (0.1f + 0.2f * n + 0.05f * std::sin(0.06f * time_ + 1.9f * n)) * b.getWidth();
            const float cy = horizon(b) + (0.1f * std::sin(1.3f * n) + 0.03f * std::sin(0.09f * time_ + n)) *
                                              b.getHeight();
            const float w = (0.17f + 0.04f * std::sin(2.1f * n)) * b.getWidth(), h = 0.26f * b.getHeight();
            // A round gradient drawn flat, as a bank lies.
            juce::Graphics::ScopedSaveState save(g);
            g.addTransform(juce::AffineTransform::scale(1.0f, h / w, cx, cy));
            const auto fog = card_.theme().colours.textSecondary;
            g.setGradientFill(
                juce::ColourGradient(fog.withAlpha(thick), cx, cy, fog.withAlpha(0.0f), cx + w, cy, true));
            g.fillEllipse(juce::Rectangle<float>(2.0f * w, 2.0f * w).withCentre({cx, cy}));
        }
    }

    // The texture in the same air: wind in streaks, the bow's hair drawn at a slant across
    // the wires, rain falling, dust hanging. As much of it as Density, as bright as it is loud.
    void paintTexture(juce::Graphics& g, juce::Rectangle<float> b) const
    {
        const int kind =
            juce::jlimit(0, ha::textureCount - 1, static_cast<int>(std::lround(card_.param(ha::texture))));
        const float set = card_.param(ha::textureLevel) * 0.01f;
        const float strength = std::sqrt(sounding() ? texture_ : 0.3f * set);
        if (strength < 0.01f)
            return;
        const float dense = card_.param(ha::density) * 0.01f;
        const int marks = static_cast<int>(16.0f + 80.0f * dense);
        for (int i = 0; i < marks; ++i)
        {
            const float n = static_cast<float>(i), own = scatter(i, 0.7548777f);
            const float across = scatter(i, 0.6180339f), down = scatter(i, 0.4142135f);
            const auto colour = hues_.texture.withAlpha(strength * (0.14f + 0.36f * own));
            g.setColour(colour);
            if (kind == ha::wind)
            {
                const float x = std::fmod(across + time_ * (0.015f + 0.04f * own), 1.2f) - 0.1f;
                const float y = down + 0.02f * std::sin(0.7f * time_ + n);
                g.fillRoundedRectangle(b.getX() + x * b.getWidth(),
                                       b.getY() + y * b.getHeight(),
                                       24.0f + 60.0f * own,
                                       1.0f,
                                       0.5f);
            }
            else if (kind == ha::bow)
            {
                const auto wire = static_cast<size_t>(i) % ha::stringCount;
                const float x = b.getX() + std::fmod(across + 0.02f * time_, 1.0f) * b.getWidth();
                const float y = wireY(wire, b), half = 5.0f + 9.0f * own;
                g.drawLine(x - half, y + 2.5f, x + half, y - 2.5f, 1.0f);
            }
            else if (kind == ha::rain)
            {
                const float fall = std::fmod(down + time_ * (0.5f + 0.4f * own), 1.1f) - 0.05f;
                const float x = b.getX() + across * b.getWidth(), y = b.getY() + fall * b.getHeight();
                g.drawLine(x, y, x - 2.0f, y + 7.0f + 7.0f * own, 1.0f);
            }
            else
            {
                const float x = std::fmod(across + 0.006f * time_ * (own - 0.5f) + 1.0f, 1.0f);
                const float y = std::fmod(down + 0.01f * time_, 1.0f);
                const float size = i % 9 == 0 ? 2.4f : 1.4f;
                g.fillEllipse(b.getX() + x * b.getWidth(), b.getY() + y * b.getHeight(), size, size);
            }
        }
    }

    // The wires' heights, from the lowest at the bottom; `place` counts up from it.
    float wireY(size_t place, juce::Rectangle<float> b) const
    {
        const float top = b.getY() + 38.0f, bottom = b.getBottom() - 16.0f;
        return bottom - (bottom - top) * static_cast<float>(place) / (ha::stringCount - 1);
    }

    void paintWires(juce::Graphics& g, juce::Rectangle<float> b) const
    {
        const auto& theme = card_.theme();
        const float left = b.getX() + 44.0f, right = b.getRight() - 12.0f, length = right - left;
        const float reach = 0.46f * (b.getHeight() - 54.0f) / (ha::stringCount - 1);
        g.setFont(theme.font(Theme::Face::mono, theme.fonts.size.micro, theme.fonts.weight.medium));
        for (size_t place = 0; place < order_.size(); ++place)
        {
            const size_t i = order_[place];
            const auto& string = strings_[i];
            const float y = wireY(place, b);
            const float set = ha::stringLevel(string, static_cast<int>(i), card_.param(ha::balance));
            const float now = sounding() ? level_[i] : 0.0f;
            const auto hue =
                hues_.strings.interpolatedWith(hues_.tone, static_cast<float>(place) / (ha::stringCount - 1));
            // Where it swings to: its loops, faint at the level it is set to when nothing plays.
            const float swing = reach * std::sqrt(sounding() ? now : 0.35f * set);
            const int loops = std::max(1, static_cast<int>(std::lround(2.0 * string.ratio())));
            constexpr int points = 96;
            juce::Path wire, loop;
            // An eighth of a cycle in, so that the root pair, which slip opposite ways,
            // part as they cancel and meet as they swell.
            const float at = std::cos(twoPi * (slip_[i] + 0.125f));
            loop.startNewSubPath(left, y);
            for (int k = 0; k <= points; ++k)
            {
                const float t = static_cast<float>(k) / points;
                const float shape = swing * std::sin(0.5f * twoPi * t * static_cast<float>(loops));
                const float x = left + t * length;
                loop.lineTo(x, y - shape);
                if (k == 0)
                    wire.startNewSubPath(x, y);
                else
                    wire.lineTo(x, y - shape * at);
            }
            for (int k = points; k >= 0; --k)
            {
                const float t = static_cast<float>(k) / points;
                loop.lineTo(left + t * length,
                            y + swing * std::sin(0.5f * twoPi * t * static_cast<float>(loops)));
            }
            loop.closeSubPath();
            g.setColour(hue.withAlpha(sounding() ? 0.1f + 0.14f * now : 0.08f));
            g.fillPath(loop);
            const float bright = sounding() ? std::sqrt(now) : 0.4f * std::sqrt(set);
            if (bright > 0.3f)
            {
                g.setColour(hue.withAlpha(0.22f * bright));
                g.strokePath(wire, juce::PathStrokeType(4.0f));
            }
            g.setColour(hue.withAlpha(0.25f + 0.75f * bright));
            g.strokePath(wire, juce::PathStrokeType(1.3f));
            // Its ratio to the root, at the peg.
            g.setColour(theme.colours.textSecondary.withAlpha(0.6f + 0.4f * bright));
            const auto ratio = string.denominator == 1
                                   ? juce::String(string.numerator)
                                   : juce::String(string.numerator) + "/" + juce::String(string.denominator);
            g.drawText(ratio,
                       juce::Rectangle<float>(b.getX() + 8.0f, y - 6.0f, 28.0f, 12.0f),
                       juce::Justification::centredRight);
        }
    }

    void paintReadouts(juce::Graphics& g, juce::Rectangle<float> b) const
    {
        const auto& theme = card_.theme();
        auto row = b.reduced(10.0f, 8.0f).removeFromTop(16.0f);
        g.setFont(theme.value());
        g.setColour(sounding() ? theme.colours.textPrimary : theme.colours.textTertiary);
        g.drawText(sounding() ? juce::String(core::noteName(note_)) : juce::String("No note"),
                   row.removeFromLeft(56.0f),
                   juce::Justification::centredLeft);
        g.setColour(theme.colours.textSecondary);
        const float beats = card_.param(ha::beat);
        g.drawText(beats < 0.005f ? juce::String("No beating")
                                  : "One beat in " + juce::String(1.0f / beats, beats > 1.0f ? 2 : 1) + " s",
                   row.removeFromLeft(160.0f),
                   juce::Justification::centredLeft);
    }

    ModuleCard& card_;
    const Hues& hues_;
    CornerChoice tuning_, octave_;
    std::array<ha::String, ha::stringCount> strings_{};
    std::array<size_t, ha::stringCount> order_{};
    std::array<float, ha::stringCount> level_{}, slip_{};
    float texture_ = 0.0f, time_ = 0.0f;
    int note_ = -1;
    juce::Point<float> start_;
};

// ----- the editor ---------------------------------------------------------------------------------

class HaarCard final : public ModuleCard
{
public:
    HaarCard(const Theme& theme, CardHost& host, core::Id channelId, const core::Insert& insert)
        : ModuleCard(theme, host, channelId, insert), hues_(theme), sea_(*this, hues_),
          kind_(theme, hues_.texture)
    {
        addAndMakeVisible(sea_);
        const auto seconds = [](double v)
        {
            return v < 1.0 ? juce::String(static_cast<int>(std::lround(v * 1000.0))) + " ms"
                           : juce::String(v, v < 10.0 ? 1 : 0) + " s";
        };
        const auto hz = [](double v) { return compactHzText(v); };
        const auto knob = [this](int p,
                                 const juce::String& label,
                                 juce::Colour hue,
                                 std::function<juce::String(double)> format = {}) -> Knob*
        {
            auto& k = addKnob(p, label);
            k.setArcColour(hue);
            if (format)
                k.format = std::move(format);
            return &k;
        };
        panels_ = {
            {"STRINGS",
             hues_.strings,
             3,
             cellW,
             {knob(ha::balance, "Balance", hues_.strings),
              knob(ha::beat, "Beat", hues_.strings, [](double v) { return juce::String(v, 2) + " Hz"; }),
              knob(ha::shape, "Shape", hues_.strings),
              knob(ha::sub, "Sub", hues_.strings),
              knob(ha::width, "Width", hues_.strings),
              knob(ha::stagger, "Stagger", hues_.strings)},
             {}},
            {"TEXTURE",
             hues_.texture,
             2,
             wideCell,
             {knob(ha::textureLevel, "Level", hues_.texture),
              knob(ha::density, "Density", hues_.texture),
              knob(ha::focus, "Focus", hues_.texture),
              knob(ha::height,
                   "Height",
                   hues_.texture,
                   [](double v) { return "+" + juce::String(v, 1) + " oct"; })},
             {}},
            {"MOVEMENT",
             hues_.movement,
             2,
             cellW,
             {knob(ha::pace, "Pace", hues_.movement, seconds),
              knob(ha::swell, "Swell", hues_.movement),
              knob(ha::sway, "Sway", hues_.movement),
              knob(ha::waver, "Waver", hues_.movement)},
             {}},
            {"TONE",
             hues_.tone,
             2,
             cellW,
             {knob(ha::cutoff, "Cutoff", hues_.tone, hz),
              knob(ha::resonance, "Reso", hues_.tone),
              knob(ha::keyTrack, "Key track", hues_.tone),
              knob(ha::drive, "Drive", hues_.tone)},
             {}},
            {"ENVELOPE",
             hues_.envelope,
             2,
             cellW,
             {knob(ha::rise, "Rise", hues_.envelope, seconds),
              knob(ha::fall, "Fall", hues_.envelope, seconds),
              knob(ha::velocity, "Velocity", hues_.envelope),
              knob(ha::level, "Level", hues_.envelope)},
             {}},
            {"SPACE",
             hues_.space,
             2,
             cellW,
             {knob(ha::decay, "Decay", hues_.space, seconds),
              knob(ha::shimmer, "Shimmer", hues_.space),
              knob(ha::damping, "Damping", hues_.space, hz),
              knob(ha::mix, "Mix", hues_.space)},
             {}},
        };
        kind_.setComponentID("texture");
        kind_.setChoices(info(ha::texture));
        kind_.setTooltip("What the texture is made of");
        kind_.onChoose = [this](int i)
        {
            beginGesture("Texture");
            setParam(ha::texture, static_cast<float>(i));
            endGesture();
            paramsChanged();
        };
        addAndMakeVisible(kind_);
        presets_.onApply = [this](const std::vector<float>& values, const juce::String& name)
        { applyValues(values, "Preset " + name); };
        addAndMakeVisible(presets_);
        paramsChanged();
    }

    int preferredWidth() const override
    {
        int w = (static_cast<int>(panels_.size()) - 1) * gap + 2 * theme_.spacing.sm;
        for (const auto& p : panels_)
            w += p.columns * p.cell + 2 * pad;
        return w;
    }
    int preferredBodyHeight() const override
    {
        return headerH + seaH + gap + captionH + 2 * knobCellHeight() + 2 * pad + theme_.spacing.sm;
    }

private:
    static constexpr int headerH = 46, seaH = 168, captionH = 20, cellW = 56, wideCell = 60, gap = 8, pad = 8;

    struct Panel
    {
        const char* title;
        juce::Colour hue;
        int columns, cell;
        std::vector<Knob*> knobs;
        juce::Rectangle<int> bounds;
    };

    void layoutBody(juce::Rectangle<int> body) override
    {
        auto header = body.removeFromTop(headerH);
        wordmark_ = header.removeFromLeft(300);
        constexpr int lights = ha::voiceCount * 9 + 4;
        voices_ = header.removeFromRight(lights).withSizeKeepingCentre(lights, 12);
        header.removeFromRight(theme_.spacing.lg);
        presetBar_ = header.removeFromRight(260).withSizeKeepingCentre(260, theme_.sizes.controlCompact);
        presets_.setBounds(presetBar_);
        const int panelH = captionH + 2 * knobCellHeight() + 2 * pad;
        auto lower = body.removeFromBottom(panelH);
        body.removeFromBottom(gap);
        sea_.setBounds(body);
        int x = lower.getX();
        for (auto& p : panels_)
        {
            p.bounds = {x, lower.getY(), p.columns * p.cell + 2 * pad, panelH};
            auto inner = p.bounds.reduced(pad);
            const auto caption = inner.removeFromTop(captionH);
            if (p.knobs.front() == panels_[1].knobs.front())
                kind_.setBounds(
                    caption.withTrimmedBottom(4).withLeft(caption.getRight() - kind_.preferredWidth()));
            layoutKnobs(inner, p.columns, p.knobs);
            x += p.bounds.getWidth() + gap;
        }
    }

    void paint(juce::Graphics& g) override
    {
        const auto& c = theme_.colours;
        const auto bounds = getLocalBounds().toFloat();
        juce::Path body;
        body.addRoundedRectangle(bounds, theme_.radius.md);
        g.setGradientFill(juce::ColourGradient(
            c.canvas.darker(0.4f), 0.0f, bounds.getY(), c.surface0, 0.0f, bounds.getBottom(), false));
        g.fillPath(body);
        paintWordmark(g);
        paintVoices(g);
        for (const auto& p : panels_)
            paintPanel(g, p);
        const auto bar = presetBar_.toFloat();
        g.setColour(c.surface1.withAlpha(0.8f));
        g.fillRoundedRectangle(bar, bar.getHeight() * 0.5f);
        g.setColour(c.lineSubtle);
        g.drawRoundedRectangle(bar.reduced(0.5f), bar.getHeight() * 0.5f, 1.0f);
    }

    void paintPanel(juce::Graphics& g, const Panel& p) const
    {
        const auto& c = theme_.colours;
        const auto r = p.bounds.toFloat();
        g.setColour(c.surface1.withAlpha(0.68f));
        g.fillRoundedRectangle(r, theme_.radius.md);
        g.setColour(c.lineSubtle);
        g.drawRoundedRectangle(r.reduced(0.5f), theme_.radius.md, 1.0f);
        auto caption = p.bounds.reduced(pad).removeFromTop(captionH - 4);
        // A wire's peg.
        g.setColour(p.hue);
        g.fillRoundedRectangle(caption.removeFromLeft(3).toFloat().withSizeKeepingCentre(3.0f, 10.0f), 1.5f);
        caption.removeFromLeft(theme_.spacing.xs + 1);
        g.setFont(theme_.captionCaps());
        g.setColour(c.textSecondary);
        g.drawText(p.title, caption, juce::Justification::centredLeft);
    }

    void paintWordmark(juce::Graphics& g) const
    {
        const auto area = wordmark_.toFloat();
        const auto font = theme_.font(Theme::Face::ui, 26.0f, theme_.fonts.weight.regular);
        juce::GlyphArrangement glyphs;
        float x = area.getX() + 4.0f;
        const float baseline = area.getCentreY() + 4.0f;
        for (const auto ch : juce::String("HAAR"))
        {
            juce::GlyphArrangement one;
            one.addLineOfText(font, juce::String::charToString(ch), x, baseline);
            const float w = one.getBoundingBox(0, -1, true).getWidth();
            glyphs.addGlyphArrangement(one);
            x += w + 9.0f;
        }
        juce::Path text;
        glyphs.createPath(text);
        const auto box = text.getBounds();
        // The letters' feet stand in the fog.
        g.setGradientFill(juce::ColourGradient(theme_.colours.textPrimary,
                                               0.0f,
                                               box.getY(),
                                               hues_.strings.withAlpha(0.45f),
                                               0.0f,
                                               box.getBottom(),
                                               false));
        g.fillPath(text);
        g.setFont(theme_.font(Theme::Face::ui, theme_.fonts.size.micro, theme_.fonts.weight.medium));
        g.setColour(theme_.colours.textTertiary);
        g.drawText(juce::String::fromUTF8("DRONE SYNTH  \xc2\xb7  NORTHLIGHT"),
                   juce::Rectangle<float>(box.getRight() + 12.0f, baseline - 10.0f, 160.0f, 12.0f),
                   juce::Justification::centredLeft);
    }

    void paintVoices(juce::Graphics& g) const
    {
        for (int i = 0; i < ha::voiceCount; ++i)
        {
            const auto r =
                juce::Rectangle<float>(6.0f, 6.0f)
                    .withCentre({static_cast<float>(voices_.getX()) + 4.0f + static_cast<float>(i) * 9.0f,
                                 static_cast<float>(voices_.getCentreY())});
            const bool lit = i < activeVoices_;
            if (lit)
            {
                g.setColour(hues_.tone.withAlpha(0.3f));
                g.fillEllipse(r.expanded(3.0f));
            }
            g.setColour(lit ? hues_.tone : theme_.colours.surface3);
            g.fillEllipse(r);
        }
    }

    // The knobs repaint themselves; only the sea, the chips and the bar follow the rest.
    bool repaintsChangedParameters() const noexcept override { return true; }
    void paramsChanged() override
    {
        presets_.setValues(values());
        kind_.selected =
            juce::jlimit(0, ha::textureCount - 1, static_cast<int>(std::lround(param(ha::texture))));
        kind_.repaint();
        sea_.follow();
    }

    void framesArrived(double elapsedMs) override
    {
        if (historySize() > 0)
            if (const int voices = static_cast<int>(std::lround(historyAt(historySize() - 1).reduction));
                voices != activeVoices_)
            {
                activeVoices_ = voices;
                repaint(voices_.expanded(4));
            }
        sinceDrawn_ += elapsedMs;
        if (sinceDrawn_ < 40.0)
            return;
        const double passed = std::exchange(sinceDrawn_, 0.0);
        const auto* processor = liveProcessor();
        const auto* activity = processor != nullptr ? ha::activity(*processor) : nullptr;
        if (activity == nullptr)
            return;
        const bool moved = sea_.setActivity(*activity);
        // Still when nothing sounds; with reduced motion only the levels move.
        const bool drifts = sea_.sounding() && !theme_.motion.reduceMotion;
        if (drifts)
            sea_.advance(static_cast<float>(std::min(passed, 200.0) * 0.001));
        if (moved || drifts)
            sea_.repaint();
    }

    Hues hues_;
    SeaDisplay sea_;
    CornerChoice kind_;
    std::vector<Panel> panels_;
    PresetBar presets_{theme_, ha::type, true};
    juce::Rectangle<int> wordmark_, voices_, presetBar_;
    int activeVoices_ = 0;
    double sinceDrawn_ = 0.0;
};
} // namespace

std::unique_ptr<ModuleCard>
createHaarEditor(const Theme& theme, CardHost& host, core::Id channelId, const core::Insert& insert)
{
    return std::make_unique<HaarCard>(theme, host, channelId, insert);
}

} // namespace northlight::ui::strip
