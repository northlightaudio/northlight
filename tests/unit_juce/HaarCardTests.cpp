// Haar's face (screens/plugins.md 7.4k): the sea's drag, and that it moves while a note
// sounds and rests when none does.
#include "UiPerf.h"
#include "core/Command.h"
#include "core/Model.h"
#include "engine/Midi.h"
#include "plugins/BuiltIns.h"
#include "plugins/Haar.h"
#include "ui/Theme.h"
#include "ui/strip/BuiltInCards.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <memory>
#include <utility>
#include <vector>

using namespace northlight;
namespace ha = plugins::haar;

namespace
{
// A live Haar and its card, recording the parameter commands the card sends.
struct Rig
{
    std::shared_ptr<engine::InsertProcessor> live = plugins::BuiltInFactory().create(ha::type);
    core::Insert insert;
    ui::strip::CardHost host;
    std::unique_ptr<ui::strip::ModuleCard> card;
    std::vector<std::pair<int, float>> sent;
    int gestures = 0;

    Rig()
    {
        live->prepare(48000.0, 256);
        live->setBypassed(false);
        insert.id = 51;
        insert.type = ha::type;
        insert.params = plugins::defaultParameters(insert.type);
        host.liveInsert = [this](core::Id) { return live; };
        host.onCommand = [this](std::unique_ptr<core::Command> c)
        {
            if (auto* set = dynamic_cast<core::SetInsertParameter*>(c.get()))
                sent.emplace_back(set->parameter(), set->value());
        };
        host.onGestureBegin = [this](const std::string&) { ++gestures; };
        host.onGestureEnd = [] {};
        card = ui::strip::createBuiltInCard(ui::Theme::dark(), host, core::masterId, insert);
        REQUIRE(card != nullptr);
        card->setBounds(0, 0, card->preferredWidth(), card->preferredBodyHeight() + 34);
        card->setVisible(true);
        card->tick(16.0);
    }

    juce::Component& sea() const
    {
        auto* c = card->findChildWithID("sea");
        REQUIRE(c != nullptr);
        return *c;
    }

    void play(const engine::MidiEventList& events, int blocks)
    {
        std::vector<float> l(256), r(256);
        for (int b = 0; b < blocks; ++b)
        {
            live->processMidi(b == 0 ? events : engine::MidiEventList(1), l.data(), r.data(), 256);
            card->tick(16.0);
        }
    }

    float last(int parameter) const
    {
        const auto it = std::find_if(
            sent.rbegin(), sent.rend(), [parameter](const auto& s) { return s.first == parameter; });
        REQUIRE(it != sent.rend());
        return it->second;
    }
};

juce::MouseEvent at(juce::Component& c, juce::Point<float> from, juce::Point<float> to)
{
    const auto now = juce::Time::getCurrentTime();
    return {juce::Desktop::getInstance().getMainMouseSource(),
            to,
            juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier),
            0.0f,
            0.0f,
            0.0f,
            0.0f,
            0.0f,
            &c,
            &c,
            now,
            from,
            now,
            1,
            from != to};
}
} // namespace

TEST_CASE("Dragging across Haar's sea sets the beating and up it the balance, as one gesture", "[ui][haar]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    Rig rig;
    auto& sea = rig.sea();
    const juce::Point<float> start{300.0f, 100.0f};
    sea.mouseDown(at(sea, start, start));
    CHECK(rig.sent.empty()); // a click alone is not an edit
    sea.mouseDrag(at(sea, start, start.translated(80.0f, -30.0f)));
    CHECK(rig.last(ha::beat) > rig.insert.params[ha::beat]);
    CHECK(rig.last(ha::balance) > rig.insert.params[ha::balance]);
    // All the way to the left: no beating at all.
    sea.mouseDrag(at(sea, start, start.translated(-2000.0f, 2000.0f)));
    CHECK(rig.last(ha::beat) == 0.0f);
    CHECK(rig.last(ha::balance) == 0.0f);
    sea.mouseUp(at(sea, start, start));
    CHECK(rig.gestures == 1);
}

TEST_CASE("Haar's face moves only its sea while a note sounds, and rests when none does", "[ui][haar]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    // With reduced motion the sea does not drift, whatever this machine asks for.
    const bool reduced = ui::Theme::dark().motion.reduceMotion;
    ui::Theme::setReduceMotion(false);
    Rig rig;
    rig.live->setParameter(ha::rise, 0.01f);
    rig.live->setParameter(ha::fall, 0.05f);
    rig.live->setParameter(ha::mix, 0.0f);
    auto* recorder = new uiperf::RepaintRecorder();
    recorder->setBounds(rig.card->getLocalBounds());
    rig.card->setCachedComponentImage(recorder); // the card owns it

    engine::MidiEventList on(4), off(4), none(1);
    on.noteOn(0, 45, 100);
    off.noteOff(0, 45);
    rig.play(none, 30);
    recorder->clear();
    rig.play(none, 30);
    CHECK(recorder->area.isEmpty());

    rig.play(on, 30);
    recorder->clear();
    rig.play(none, 30);
    CHECK_FALSE(recorder->everything);
    CHECK(recorder->area.getBounds() == rig.sea().getBounds());

    rig.play(off, 120);
    recorder->clear();
    rig.play(none, 30);
    CHECK(recorder->area.isEmpty());
    rig.card->setCachedComponentImage(nullptr);
    ui::Theme::setReduceMotion(reduced);
}
