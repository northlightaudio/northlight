#pragma once

#include "audio/PeakStore.h"
#include "core/CommandFwd.h"
#include "core/Model.h"
#include "core/TempoMap.h"
#include "core/VocalTiming.h"
#include "engine/Meters.h"
#include "engine/Recording.h"
#include "ui/AutomationLanes.h"
#include "ui/Icons.h"
#include "ui/KeyboardMenu.h"
#include "ui/PluginMenu.h"
#include "ui/Selection.h"
#include "ui/TakeLanes.h"
#include "ui/TempoLane.h"
#include "ui/Theme.h"
#include "ui/TrackHeader.h"
#include "ui/arrange/ArrangeKeymap.h"
#include "ui/arrange/ArrangeLayout.h"
#include "ui/arrange/ArrangeMenus.h"
#include "ui/arrange/MarkerController.h"
#include "ui/components/AccessibleItems.h"
#include "ui/edit/ClipOps.h"
#include "ui/timeline/GridLines.h"
#include "ui/timeline/TimelineViewport.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <array>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace northlight::ui
{

// The arrange view: tracks as rows, clips with waveforms drawn from the peak
// cache, a bars/beats and time ruler, a playhead that follows playback,
// horizontal zoom (Ctrl+wheel, around the pointer), vertical scroll (wheel) and
// horizontal scroll (Shift+wheel / scrollbar), and audio files dropped onto it
// become tracks at the drop position. Click the ruler or empty track space to
// locate; drag in the ruler to set the loop/punch region.
//
// Editing (Phase 6): click selects a clip (Shift adds, Ctrl toggles), drag on
// empty space lassos, drag a clip body moves the selection (across tracks too),
// drag a clip's edge trims it, drag the handle at a clip's top corner sets its
// fade, Ctrl+drag copies, Ctrl+Shift+drag a body vertically sets its gain. Moves and trims snap to the
// grid (G toggles). Keys: Delete removes (E toggles ripple: later clips close the
// gap), Ctrl+D duplicates, S splits at the playhead, J joins, X crossfades
// overlapping neighbours, Ctrl+Shift+N normalises, Left/Right nudge by a grid
// step, Ctrl+A selects all, Escape clears the selection. Every edit is issued as
// commands through onEdit (one undo step each).
//
// Markers and regions live in the ruler's lower row: M adds a marker at the
// playhead, Alt+M a region from the time selection or the loop, comma and full stop jump to
// the previous and next marker, a click on a flag selects it (and locates), a
// drag moves it (snapped), a double-click renames it, Delete removes it.
//
// Take lanes (TakeLanes, screens/comping.md): a track's take groups expand into lanes
// under its row; Alt+Up / Alt+Down play the next newer / older take in the comp
// segment at the playhead on the selected track, Alt+T shows or hides its lanes.
class ArrangeView final : public juce::Component,
                          public juce::FileDragAndDropTarget,
                          public juce::DragAndDropTarget,
                          public KeyboardMenu,
                          private juce::ChangeListener,
                          private juce::ScrollBar::Listener
{
public:
    // The theme is the shell's (Theme::dark() unless given), as the other views take it.
    explicit ArrangeView(audio::PeakStore& peaks, const Theme& theme = Theme::dark());
    ~ArrangeView() override;

    // `valuesOnly`: only values moved (gains, pans, parameters): the headers
    // update, nothing is re-laid out or repainted whole.
    void setProject(const core::Project* project, bool valuesOnly = false);
    void setPlayhead(core::SamplePosition position, bool playing, bool recording);
    // The loop/punch region, drawn in the ruler and over the lanes; set by dragging
    // in the ruler.
    void setRegion(core::SamplePosition start, core::SamplePosition end, bool loop, bool punch);
    // Names of the device's active inputs, in callback order, for the track headers.
    void setInputChoices(std::vector<InputChoice> choices);
    void setMidiInputNames(std::vector<std::string> names);
    // Live state per track (same order as the project's tracks): whether the input is
    // being heard, and whether a recording is in progress.
    void setMonitoringStates(const std::vector<bool>& monitoring, bool recording);
    // The recording in progress (screens/arrange.md "Recording clip"): the window's
    // timer has the session bring this up to date each frame, then calls
    // liveRecordingChanged(). Each audio take draws as a growing clip in `record`
    // with its waveform so far, placed where its clip will land; each MIDI take
    // as the clip it will become, with the notes played so far.
    engine::LiveRecording& liveRecording() noexcept { return live_; }
    void liveRecordingChanged();

    std::function<void(core::SamplePosition)> onLocate;
    std::function<void(core::SamplePosition, core::SamplePosition)> onRegionChanged;
    std::function<void(core::Id, int, const std::string&)> onTrackInputChanged; // channel, or a bus name
    std::function<void(core::Id, bool)> onTrackArmChanged;
    std::function<void(core::Id, core::MonitorMode)> onTrackMonitorChanged;
    // Files dropped on the view, with the timeline position under the pointer
    // (snapped) and the audio track they land on: invalidId when dropped below
    // the last lane (or on a lane that takes no audio), for a new track per file.
    std::function<void(const std::vector<juce::File>&, core::SamplePosition, core::Id track)> onImportFiles;
    // A missing clip's "Locate…" link was clicked: the media path it looks for.
    std::function<void(const std::string& mediaPath)> onLocateMedia;
    // Extensions the drop target accepts, e.g. "*.wav;*.flac".
    void setAcceptedExtensions(const juce::String& wildcards);

    // ----- editing ----------------------------------------------------------------
    // An edit: the commands that make it, as one undo step with this name.
    std::function<void(std::vector<std::unique_ptr<core::Command>>, const std::string&)> onEdit;
    std::function<void(core::Id trackId, core::Id clipId)> onNormalise;
    // An audio clip's voice to notes on a new MIDI track (hum: a melody; beatbox: drums).
    std::function<void(core::Id trackId, core::Id clipId, core::VoiceMode mode)> onConvertToMidi;
    // Freeze (render and play the render) or unfreeze a track.
    std::function<void(core::Id trackId, bool freeze)> onFreezeTrack;
    // Stretch a clip to the project's tempo (the owner asks for the clip's tempo).
    std::function<void(core::Id trackId, core::Id clipId)> onConformClip;
    // How far a stretched clip's render has got (0..1), for its header tag.
    std::function<double(const core::AudioClip&)> stretchProgress;
    // "Open in Sampler" on an audio clip's menu: a new Sampler instrument plays it.
    std::function<void(core::Id trackId, core::Id clipId)> onOpenInSampler;
    // The playhead position the split key uses (the engine's, not the heard one).
    std::function<core::SamplePosition()> playheadForEdits;
    // Editing keys (the window forwards every key here first). True when handled.
    bool handleEditKey(const juce::KeyPress& key);
    bool snapEnabled() const noexcept { return snap_; }
    bool rippleEnabled() const noexcept { return ripple_; }
    // The snap grid: 0 = adaptive (bar/beat/sub-beat by zoom), 1 = bar, 4 = beat,
    // 8 = 1/8, 16 = 1/16, 32 = 1/32 (interaction.md 10.3).
    void setSnapGrid(int division);
    int snapGrid() const noexcept { return snapGrid_; }
    juce::String snapGridName() const;
    // Zoom: by a factor around the view's centre, to fit the project, or to the selection.
    void zoomBy(double factor);
    void zoomToFit();
    void zoomToSelection();
    void setSnapEnabled(bool on);
    void setRippleEnabled(bool on);
    // Snap, the snap grid or ripple changed (a key, a menu, a setter): the owner
    // updates what shows them, instead of asking every frame.
    std::function<void()> onEditModesChanged;

    using ClipRef = edit::ClipRef; // a MIDI clip (Track::midiClips) or an audio clip
    // Double-click on a MIDI clip: open it in the piano roll.
    std::function<void(core::Id trackId, core::Id clipId)> onOpenMidiClip;
    // An audio clip was double-clicked: the audio editor opens on it.
    std::function<void(core::Id trackId, core::Id clipId)> onOpenAudioClip;
    // Track selection (a click on a header or a lane) and clip selection changes.
    std::function<void(core::Id trackId)> onTrackSelected;
    std::function<void()> onSelectionChanged;
    // The selected track is ui::Selection's, the one owner: the shell's, given
    // here, or (without one, as in tests) the view's own. A click on a header or
    // lane asks for it through onTrackSelected; the owner selects, and calls
    // setSelectedTrack to have the view show it.
    void setSelection(const Selection* selection);
    // Shows the selection's track (without a shared Selection, selects it first).
    void setSelectedTrack(core::Id trackId);
    core::Id selectedTrack() const noexcept { return trackSelection().channel(); }
    // Several tracks can be selected (a click selects one, Ctrl+click toggles,
    // Shift+click selects the run from the last one, Up/Down move): the shared
    // Selection holds the one in focus, this view the rest. Track actions (arm,
    // mute, solo, colour, delete, move, folder, freeze, duplicate) apply to all
    // of them, and a time range spans them. In row order; the selected channel
    // alone when it is the only one.
    std::vector<core::Id> selectedTracks() const;
    void selectTracks(const std::vector<core::Id>& tracks); // the first takes the focus
    // Up / Down: the track above or below (Shift extends the selection). Focus on
    // a track header follows to the new track's header.
    void moveTrackSelection(int direction, bool extend);
    // Ctrl+Left / Right (interaction.md 10.4): the previous or next clip on the
    // selected track (Shift extends); with none selected there, the nearest clip
    // before or after the playhead. Scrolls it into view. False when there is none.
    bool stepClipSelection(int direction, bool extend);
    // Shift+F10 or the Menu key: the selected clip's menu, else the time
    // selection's, else the selected track's, where a right-click would open it.
    bool showKeyboardMenu() override;
    // The window's Tab cycle (shell/FocusCycle): of the track headers, only the
    // selected track's (the first, with none selected) and its controls are
    // stops; Up and Down move between tracks.
    bool skippedByTab(const juce::Component& component) const;
    // Shift+M / Shift+S / Shift+R: the selected tracks' mute, solo or arm, all set
    // to the opposite of the focused one's.
    void toggleMuteSelectedTracks();
    void toggleSoloSelectedTracks();
    void toggleArmSelectedTracks();
    // The empty state's actions (screens/shell.md).
    std::function<void()> onAddAudioTrack, onImportRequested, onAddBus;
    // The plugins its "New instrument" menus offer (the shell's shared sources).
    void setPluginSources(const PluginSources* sources) noexcept { pluginSources_ = sources; }
    void openAddTrackMenu() { menus_.addTrackMenu(); } // as the "+" button does
    // A MIDI track with a new instrument channel playing `type` (empty: the
    // default instrument).
    std::function<void(const std::string& type)> onAddMidiTrack;
    // A MIDI track playing an existing instrument channel (invalidId: nothing).
    std::function<void(core::Id channel)> onAddMidiTrackPlaying;
    const std::vector<ClipRef>& selection() const noexcept { return selection_; }
    // Single commands from the headers (mute, solo, gain, pan, name, colour, output,
    // reorder, delete) and their gestures.
    std::function<void(std::unique_ptr<core::Command>)> onCommand;
    std::function<void(const std::string& name)> onGestureBegin;
    std::function<void()> onGestureEnd;
    // The meter reading of a track (by index) for the headers; pushMeters() polls
    // it once per UI frame.
    std::function<rt::MeterBlock::Reading(int trackIndex)> trackMeter;
    void pushMeters();
    // The time selection (interaction.md): a range across the selected tracks,
    // empty when end <= start.
    core::SamplePosition timeSelectionStart() const noexcept { return timeSelStart_; }
    core::SamplePosition timeSelectionEnd() const noexcept { return timeSelEnd_; }
    void setFollowPlayhead(bool follow) { followPlayhead_ = follow; }
    // The time view, for views that link their zoom to this one.
    double samplesPerPixel() const noexcept { return view_.samplesPerPixel; }
    core::SamplePosition scrollPosition() const noexcept { return view_.first; }
    const TimelineViewport& viewport() const noexcept { return view_; }
    core::SamplePosition visibleSamplesForBenchmark() const noexcept { return visibleSamples(); }
    void setScroll(core::SamplePosition firstVisible);
    // Zoom and scroll together (an editor linked to this view zoomed or scrolled).
    void setTimeView(double samplesPerPixel, core::SamplePosition firstVisible);
    bool followPlayhead() const noexcept { return followPlayhead_; }
    // The row height: size.trackRowMin, trackRow or trackRowLarge.
    void setRowHeight(int height);
    // The track headers' width (size.trackHeaderWidth), as the boundary drag sets it,
    // clamped to 160..360.
    void setHeaderWidth(int width);
    int currentRowHeight() const noexcept { return rowHeight; }
    // The tools (interaction.md), keys 1 to 7: select; range (a drag in a lane
    // selects a time range across the selected tracks); pencil (a drag in a MIDI
    // track's empty space draws a new clip, a click a bar-long one); erase (a
    // click or a sweep deletes clips); split (a click cuts the clip at the
    // pointer, Shift+click every track there, Alt off the grid); glue (a click joins a clip with
    // the next); mute (a click or a sweep mutes or unmutes clips).
    enum class Tool
    {
        select,
        range,
        pencil,
        erase,
        split,
        glue,
        mute,
    };
    static constexpr int toolCount = 7;
    static const char* toolName(Tool tool) noexcept; // "select", "range", ... (launch flags)
    void setTool(Tool tool);
    Tool tool() const noexcept { return tool_; }
    std::function<void(Tool)> onToolChanged;
    // The clipboard: Ctrl+C/X copy or cut the selected clips, Ctrl+V pastes them
    // at the playhead on the selected track (keeping their spacing and track offsets).
    void copySelection();
    void cutSelection();
    void paste();
    // Ctrl+M: mutes the selected clips when any plays, otherwise unmutes them.
    void toggleMuteSelection();
    // Launch flags and captures: the clip menu on the first clip, and the
    // pointer resting at a point in the view (as if the mouse were there).
    void openFirstClipMenu();
    // Launch flags and captures: the selected track's menu (at its header), the
    // time selection's menu, rows first..last selected, a bar's position (from 1),
    // and points first..last of the first open automation lane with points.
    void openTrackMenu();
    void openRangeMenu();
    void selectRows(int first, int last);
    core::SamplePosition positionOfBar(double bar) const;
    void selectAutomationPoints(int first, int last);
    void pointerAt(juce::Point<int> p, juce::ModifierKeys mods = {});
    juce::Point<int> pointOnRow(int row, double bar) const; // bar as the ruler counts, from 1
    bool clipboardEmpty() const noexcept { return clipboard_.empty(); }
    // Renames the selected track inline (F2).
    void renameSelectedTrack();
    // F2 (interaction.md 10.4): the selected clip's name when a clip is selected,
    // otherwise the selected track's.
    void renameSelected();
    // An inline field over the clip's header (Enter renames, Esc or focus loss cancels).
    void renameClip(const ClipRef& ref);
    // Clips moved or copied in time take their track's automation under them
    // along (screens/arrange.md "Automation"); on by default, in the ruler's menu.
    void setAutomationFollowsClips(bool on) { automationFollows_ = on; }
    bool automationFollowsClips() const noexcept { return automationFollows_; }
    bool hasTimeSelection() const noexcept { return timeSelEnd_ > timeSelStart_; }
    // The time selection (the range tool, Shift+drag in the ruler) and its edits:
    // a range across the selected tracks. Delete removes it (closing the gap with
    // ripple), cut and copy take its clips' parts, paste puts them at the playhead,
    // and the loop can be set to it.
    void setTimeSelection(core::SamplePosition start, core::SamplePosition end);
    void deleteTimeRange();
    void copyTimeRange();
    void cutTimeRange();
    void loopTimeSelection();
    void clearTimeSelection();
    // Asks the owner to set the loop region and turn looping on.
    std::function<void(core::SamplePosition, core::SamplePosition)> onLoopRange;
    void selectAll();
    void clearSelection();

    void paint(juce::Graphics& g) override;
    // The lanes' focus ring (keyboard focus only).
    void paintOverChildren(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;
    void mouseMove(const juce::MouseEvent& e) override;
    void mouseExit(const juce::MouseEvent& e) override;
    void modifierKeysChanged(const juce::ModifierKeys& mods) override;
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override;

    bool isInterestedInFileDrag(const juce::StringArray& files) override;
    void fileDragEnter(const juce::StringArray& files, int x, int y) override;
    void fileDragMove(const juce::StringArray& files, int x, int y) override;
    void fileDragExit(const juce::StringArray& files) override;
    void filesDropped(const juce::StringArray& files, int x, int y) override;
    // A plugin dragged from the browser ("plugin:<type>") lands on a track; an
    // audio file from its Files tab ("file:<path>") goes where a file from
    // Explorer would.
    bool isInterestedInDragSource(const SourceDetails& details) override;
    void itemDragEnter(const SourceDetails& details) override;
    void itemDragMove(const SourceDetails& details) override;
    void itemDragExit(const SourceDetails& details) override;
    void itemDropped(const SourceDetails& details) override;
    std::function<void(core::Id trackId, const std::string& type)> onInsertPlugin;
    // Where dropped files land: the lane's track when it takes them (invalidId: new
    // tracks), at the snapped position under the pointer.
    core::Id dropTrackAt(int y, const juce::StringArray& files) const;
    core::SamplePosition dropPosition(int x) const;
    // A MIDI track asked for a new instrument: make a channel for it and aim the track there.
    std::function<void(core::Id midiTrack, const std::string& type)> onPlayNewInstrument;
    // Names for insert types (the automation lanes' names).
    void setDisplayName(std::function<std::string(const std::string&)> name)
    {
        displayName_ = name;
        automation_.displayName = std::move(name);
    }
    // The meter reading of a bus (by index), for the FX track headers.
    std::function<rt::MeterBlock::Reading(int busIndex)> busMeter;
    std::function<rt::MeterBlock::Reading()> masterMeter;
    // The MIDI output device's name (empty when none is chosen), for the track menu.
    std::function<std::string()> midiOutputName;
    // A hosted plugin's parameters, for the automation lane menu.
    void setHostedParameters(std::function<const std::vector<engine::ParameterInfo>*(core::Id)> find)
    {
        automation_.hostedParameters = std::move(find);
    }
    // Opens or closes a track's automation lanes under its row (the header's A).
    void showAutomation(core::Id trackId, bool shown);
    // The tempo track under the ruler (TempoLane): its edits arrive here as one
    // command each.
    void setTempoTrackShown(bool shown);
    std::function<void(core::TempoState, const std::string& name)> onTempoEdit;
    std::function<void(bool shown)> onTempoTrackShownChanged;

private:
    friend class ArrangeMenus;
    friend class ArrangeKeymap;
    ArrangeMenus menus_{*this};
    int rulerHeight = 32; // the ruler and, when shown, the tempo track under it: where the lanes start
    int rulerOnly = 32;   // size.ruler: the markers row over the bars row
    static constexpr int tempoLaneHeight = 52;
    bool tempoShown_ = false;
    // size.trackHeaderWidth (the boundary drags 160..360): where the lanes, and time, start.
    int headerWidth() const noexcept { return view_.originX; }
    int rowHeight = 56; // size.trackRow; the corner stepper cycles min/default/large
    // A row being resized: its channel and the height it shows until release.
    core::Id resizeChannel_ = core::invalidId;
    int resizeHeight_ = 0, resizeStartHeight_ = 0;
    int scrollbarHeight = 10;
    int scrollbarWidth = 10;
    static constexpr int markersRowHeight = MarkerController::rowHeight;
    static constexpr int edgeZone = 6;   // px at a clip's ends that trim
    static constexpr int fadeHandle = 8; // px square at a clip's top corners
    static constexpr int loopHandle = 8; // px at the loop band's ends

    // Where a press on a clip lands.
    enum class Zone
    {
        none,
        move,
        trimLeft,
        trimRight,
        fadeIn,
        fadeOut,
    };
    // The drag in progress, one object per kind (arrange/ArrangeGestures.h): it
    // keeps its own preview state, and the view asks it how the clips it touches
    // look meanwhile. Null when nothing is dragged.
    class Gesture;
    class HeaderResizeGesture;
    class PanGesture;
    class RowResizeGesture;
    class TakesGesture;
    class DrawGesture;
    class RegionGesture;
    class LoopGesture;
    class TimeSelectGesture;
    class MarkerGesture;
    class LassoGesture;
    class MoveGesture;
    class TrimGesture;
    class StretchGesture;
    class FadeGesture;
    class GainGesture;
    class SweepGesture;
    std::unique_ptr<Gesture> gesture_;

    void changeListenerCallback(juce::ChangeBroadcaster*) override;
    void scrollBarMoved(juce::ScrollBar*, double newRangeStart) override;

    double sampleRate() const noexcept;
    // Where a clip's vocal timing edits play its media, built once per project change.
    const core::VocalTiming& timingOf(const core::AudioClip& clip);
    int xForSample(core::SamplePosition s) const noexcept;
    core::SamplePosition sampleForX(int x) const noexcept;
    core::SamplePosition visibleSamples() const noexcept;
    core::SamplePosition contentLength() const noexcept;
    void setZoom(double samplesPerPixel, int anchorX);
    void setVerticalScroll(int firstRowPixel);
    void updateScrollbar();
    void rebuildHeaders();
    void layoutHeaders();
    int contentHeight() const noexcept;
    int lanesHeight() const noexcept { return getHeight() - rulerHeight - scrollbarHeight; }
    // Painting (arrange/ArrangePainter): one made per paint, for the area repainted.
    class Painter;
    void drawTooltip(juce::Graphics& g, const juce::String& text, juce::Point<int> at);
    juce::Colour trackColour(const core::Track& track, int row) const;
    // A clip's own colour, or its track's (clip colour 0).
    juce::Colour clipColour(const core::Track& track, std::uint32_t colour) const;
    juce::Rectangle<int> loopBand() const noexcept; // in the bars row, empty without a region
    bool mediaMissing(const std::string& path);
    // The "Missing: name" label of a missing clip (empty when it is not missing).
    const juce::String& missingLabel(const std::string& path) const;
    void refreshMissingMedia();
    // Where a missing clip's "Locate…" link is drawn and clicked: after the
    // "Missing: file.wav" line, in the part of the body on screen; empty when the
    // line leaves it no room.
    juce::Rectangle<int> locateLinkBounds(const core::AudioClip& clip, int row) const;
    static juce::String missingText(const core::AudioClip& clip);
    std::vector<const core::Track*> folderChoices(core::Id trackId) const;
    // FX tracks (buses flagged fx) show as rows under the tracks.
    // The rows after the tracks: every bus (groups and FX tracks), then the master.
    std::vector<const core::Channel*> busRows() const;
    int rowCount() const noexcept;
    const core::Channel* channelAtRow(int row) const;
    std::function<std::string(const std::string&)> displayName_;
    void reorderDrag(core::Id trackId, juce::Point<int> screen, bool released);
    // Where a track drag would drop: the track to go before (invalidId: the end of
    // the tracks), the folder the moved tracks join, and the insertion line's row
    // and indent. Buses reorder among the buses.
    struct ReorderTarget
    {
        core::Id before = core::invalidId;
        core::Id folder = core::invalidId;
        int row = -1;  // the row whose top the line marks (the row count: the end)
        int depth = 0; // folder levels, for the line's indent
        bool valid = false;
    };
    ReorderTarget reorderTarget(const std::vector<core::Id>& moving, juce::Point<int> local) const;
    void busReorderDrag(core::Id busId, juce::Point<int> screen, bool released);
    // Multi-track selection (selectedTracks): the set beyond the shared Selection's
    // channel, and the track a Shift+click runs from.
    std::vector<core::Id> trackSet_;
    core::Id trackAnchor_ = core::invalidId;
    void pressTrack(core::Id id, juce::ModifierKeys mods, bool onControl);
    bool inTrackSet(core::Id id) const noexcept;
    void pruneTrackSet();
    // A header's command, made for every selected track when the header's track is
    // one of several selected (mute, solo, colour).
    void headerCommand(std::unique_ptr<core::Command> command);
    void armTracks(core::Id pressed, bool armed);
    bool automationFollows_ = true;
    // The clipboard: clips (with, for a range copy, where the range began) or
    // automation points (AutomationLanes keeps those); the last copy pastes.
    std::optional<core::SamplePosition> clipboardOrigin_;
    std::unique_ptr<juce::TextEditor> clipNameEditor_;
    void finishTimeSelection();
    void splitAtSelection();
    juce::String positionText(core::SamplePosition position) const;
    // Snaps a wanted position to the nearest target within 6 px (clip edges on the
    // row, markers, the loop and punch edges, the playhead) or to the grid; names
    // the target in snapTargetName_ (empty for the grid).
    core::SamplePosition snapWithTargets(core::SamplePosition wanted,
                                         int row,
                                         bool relativeTo = false,
                                         core::SamplePosition original = 0);

    // ----- editing helpers --------------------------------------------------------
    int rowAtY(int y) const noexcept;        // track index or -1
    int channelRowAtY(int y) const noexcept; // any row, FX tracks included, or -1
    // Every row's channel, height and top (ArrangeLayout, content coordinates),
    // rebuilt when invalidated.
    struct RowLayout
    {
        ArrangeLayout layout;
        // What it was built from: an edit that reallocated or resized either list
        // (before the refresh that follows it) rebuilds it rather than leaving
        // pointers into the old storage.
        const core::Track* tracksData = nullptr;
        size_t tracksSize = 0;
        const core::Bus* busesData = nullptr;
        size_t busesSize = 0;
    };
    const RowLayout& rows() const;
    mutable RowLayout rows_;
    mutable bool rowsValid_ = false;
    // Row motion: a new track's row grows from nothing (its scale, 0..1), and a
    // removed one's space closes (the rows from gapRow_ on sit gapHeight_ lower,
    // easing to 0), so the tracks below glide rather than jump.
    std::map<core::Id, float> rowGrowth_;
    int gapRow_ = -1;
    float gapHeight_ = 0.0f;
    // The rows as the last structural refresh showed them, to tell what came and went.
    std::vector<core::Id> shownRowIds_;
    std::vector<int> shownRowHeights_;
    void animateRowChanges();
    // Mouse handling, by where it began and what it drags.
    void mouseDownRuler(const juce::MouseEvent& e);
    void mouseDownLanes(const juce::MouseEvent& e);
    // A new empty MIDI clip on a MIDI track over [start, end), selected.
    void addMidiClip(core::Id trackId, core::SamplePosition start, core::SamplePosition end);
    int rowHeightOf(int row) const noexcept;             // a row's height (its own, or the default)
    int rowTop(int row) const noexcept;                  // a row's top edge in view coordinates
    int resizeEdgeAt(juce::Point<int> p) const noexcept; // the row whose bottom edge is at p, or -1
    juce::Rectangle<int> rowBounds(int row) const noexcept;
    juce::Rectangle<int> clipBounds(const core::AudioClip& clip, int row) const noexcept;
    juce::Rectangle<int>
    spanBounds(core::SamplePosition start, core::SamplePosition length, int row) const noexcept;
    struct Hit
    {
        int row = -1;
        const core::Track* track = nullptr;
        const core::AudioClip* clip = nullptr;
        const core::MidiClip* midiClip = nullptr;
        Zone zone = Zone::none;
    };
    // A selected clip's span (audio or MIDI), if it still exists (edit::spanOf).
    using Span = edit::Span;
    std::optional<Span> spanOf(const ClipRef& ref) const;
    bool isSelected(const ClipRef& ref) const noexcept;
    Hit hitAt(juce::Point<int> p) const noexcept;
    bool isSelected(core::Id track, core::Id clip) const noexcept;
    void select(const ClipRef& ref, bool add);
    // Tells the owner (onSelectionChanged) when the clip selection differs from what
    // it last heard. Every path that changes selection_ ends here.
    void notifySelection();
    // The snap grid at a position (bars, beats and divisions follow the tempo track).
    core::GridStep gridAt(core::SamplePosition at) const noexcept;
    // The grid line at or before / at or after a position.
    core::SamplePosition lineAtOrBefore(core::SamplePosition s) const noexcept;
    core::SamplePosition lineAtOrAfter(core::SamplePosition s) const noexcept;
    core::SamplePosition snapped(core::SamplePosition s) const noexcept;
    // The same rule on another tempo map (the tempo track snaps a moved change on
    // the tempo before it): the grid, unless snap is off or Alt is held.
    core::SamplePosition snappedOn(const core::TempoMap& map, core::SamplePosition s) const noexcept;
    const core::AudioClip* findClip(const ClipRef& ref, const core::Track** track = nullptr) const noexcept;
    void emit(std::vector<std::unique_ptr<core::Command>> commands, const std::string& name);
    // Adds the clips a lasso (view coordinates) touches to the selection.
    void selectInLasso(juce::Rectangle<int> lasso);
    juce::Rectangle<int> lanesBounds() const noexcept; // right of the headers, under the ruler
    void deleteSelection();
    void duplicateSelection();
    void splitAtPlayhead();
    void joinSelection();
    void crossfadeSelection();
    void nudgeSelection(int direction, bool fine = false);
    void normaliseSelection();
    void removeClips(const std::vector<ClipRef>& clips);
    // The erase, split, glue and mute tools (the select tool's gestures do not
    // apply with them). Returns whether the press was taken.
    bool usesClipTool() const noexcept;
    bool mouseDownWithTool(const juce::MouseEvent& e, const Hit& hit);
    ClipRef clipAt(const Hit& hit) const noexcept;
    juce::MouseCursor toolCursor() const;
    // The split line: where a split-tool click would cut, and the area it paints.
    void updateSplitHover(juce::Point<int> p, juce::ModifierKeys mods);
    juce::Rectangle<int> splitArea() const;
    // On the grid (unless `free`: Alt) where the grid line falls inside the clip.
    core::SamplePosition splitPosition(int x, const Span& clip, bool free = false) const noexcept;
    void hoverAt(juce::Point<int> p, juce::ModifierKeys mods);
    // Markers (MarkerController): one at the playhead (or a region from the loop),
    // and a jump to the previous or next.
    void addMarkerAtPlayhead(bool region);
    void jumpToMarker(int direction);
    void mouseDoubleClick(const juce::MouseEvent& e) override;
    juce::MouseCursor cursorFor(Zone zone) const noexcept;

    const Theme& theme_;
    audio::PeakStore& peaks_;
    const core::Project* project_ = nullptr;
    core::TempoMap tempoMap_;                       // the project's, rebuilt on every setProject
    std::map<core::Id, core::VocalTiming> timings_; // of the clips drawn since then
    core::SamplePosition playhead_ = 0;
    bool playing_ = false;
    bool recording_ = false;
    engine::LiveRecording live_;
    bool hadLive_ = false;
    core::SamplePosition regionStart_ = 0, regionEnd_ = 0;
    bool loop_ = false, punch_ = false;
    std::vector<std::unique_ptr<TrackHeader>> headers_;
    std::vector<std::unique_ptr<TrackHeader>> fxHeaders_; // one per FX track, after the tracks'
    std::vector<InputChoice> inputChoices_;
    std::vector<std::string> midiInputNames_;
    // The time axis: from the headers' edge, the first visible sample, 40 px a
    // second at 48 kHz to begin with. The lanes below keep a reference to it.
    TimelineViewport view_{260, 0, 48000.0 / 40.0};
    juce::ScrollBar scrollbar_{false};
    juce::ScrollBar verticalScrollbar_{true};
    int verticalScroll_ = 0; // pixels
    bool updatingScrollbar_ = false;
    juce::StringArray acceptedExtensions_;
    bool dragOver_ = false;
    juce::Point<int> dropPoint_;
    int pluginDropRow_ = -1;
    juce::StringArray dropFiles_;
    bool followPlayhead_ = true;
    int hoverRow_ = -1;
    ClipRef hoverClip_;
    juce::Point<int> dragPoint_;
    core::SamplePosition timeSelStart_ = 0, timeSelEnd_ = 0;
    std::vector<core::Id> timeSelTracks_;
    // The missing files, each with its "Missing: name" label and that label's
    // width, measured once here rather than for every clip on every paint.
    struct MissingLabel
    {
        juce::String text;
        int width = 0;
    };
    std::unordered_map<std::string, MissingLabel> missingMedia_;
    mutable int locateWidth_ = -1; // "Locate…" in the caption font, measured on first use
    // When each media file was last looked for on disk, and whether it was there.
    struct MediaCheck
    {
        bool missing = false;
        juce::uint32 checkedMs = 0; // juce::Time::getMillisecondCounter(); 0 = never
    };
    std::unordered_map<std::string, MediaCheck> mediaChecks_;
    static constexpr juce::uint32 mediaRecheckMs = 2000;
    core::Id reorderFrom_ = core::invalidId;
    int reorderTo_ = -1;
    int reorderDepth_ = 0;
    double lastMeterMs_ = 0.0;
    Tool tool_ = Tool::select;
    juce::String snapTargetName_;
    std::vector<edit::ClipboardItem> clipboard_;
    int lastPlayheadX_ = -1;
    IconButton addTrack_, rowsSmaller_, rowsLarger_;
    // The tools, in the corner beside "+", in key order; when the corner is too
    // narrow for them, one button shows the current tool and opens a menu of all.
    IconButton selectTool_, rangeTool_, pencilTool_, eraseTool_, splitTool_, glueTool_, muteTool_;
    IconButton toolMenu_;
    std::array<IconButton*, toolCount> toolButtons() noexcept;
    void refreshToolButtons();
    // The split tool's line under the pointer.
    core::SamplePosition splitAt_ = -1;
    int splitRow_ = -1;      // the hovered clip's row, or -1 with Shift (every row)
    bool splitAll_ = false;  // Shift: every track
    bool splitFree_ = false; // Alt: off the grid
    Span splitClip_;         // the hovered clip's span
    juce::Point<int> splitPoint_;
    juce::Point<int> pointer_{-1, -1}; // the last hover position
    AutomationLanes automation_{theme_, view_};
    // A row's automation lanes: their height, and where they are (under the row
    // and its take lanes). MIDI tracks and folders have none.
    int automationHeight(int row) const noexcept;
    juce::Rectangle<int> automationBlock(int row) const noexcept;
    std::vector<int> valuesTops_;                    // the row layout at the last values refresh
    TempoLane tempoLane_{theme_, view_};             // after theme_ and view_, which it keeps references to
    MarkerController markers_{*this, theme_, view_}; // after theme_ and view_

    // editing state
    std::vector<ClipRef> selection_;
    std::vector<ClipRef> notifiedSelection_; // what onSelectionChanged last reported
    // A hashed copy of the selection, for the passes that ask about every clip
    // (paint, snapping, the lasso): built on entry by a SelectionIndex and used by
    // isSelected while one is alive, so those passes are not quadratic.
    struct ClipRefHash
    {
        size_t operator()(const ClipRef& r) const noexcept
        {
            return std::hash<core::Id>()(r.track) * 31u ^ std::hash<core::Id>()(r.clip) ^
                   (r.midi ? 0x9e37u : 0u);
        }
    };
    mutable std::unordered_set<ClipRef, ClipRefHash> selectionIndex_;
    mutable int selectionIndexDepth_ = 0;
    class SelectionIndex
    {
    public:
        explicit SelectionIndex(const ArrangeView& view) : view_(view)
        {
            if (view_.selectionIndexDepth_++ == 0)
                view_.selectionIndex_ = {view_.selection_.begin(), view_.selection_.end()};
        }
        ~SelectionIndex()
        {
            if (--view_.selectionIndexDepth_ == 0)
                view_.selectionIndex_.clear();
        }
        SelectionIndex(const SelectionIndex&) = delete;
        SelectionIndex& operator=(const SelectionIndex&) = delete;

    private:
        const ArrangeView& view_;
    };
    std::vector<ClipRef> pressSelection_; // the selection when the button went down
    bool snap_ = true;
    int snapGrid_ = 0;
    bool ripple_ = false;
    juce::Point<int> dragStart_;  // pointer at mouse down
    bool draggedFar_ = false;     // the pointer moved since
    bool stretchPending_ = false; // a drawn clip's stretch is still rendering: repaint next frame
    const Selection* sharedSelection_ = nullptr;
    Selection ownSelection_; // without a shared one
    const Selection& trackSelection() const noexcept
    {
        return sharedSelection_ != nullptr ? *sharedSelection_ : ownSelection_;
    }
    void showSelectedTrack();
    juce::TextButton addAudio_{"Add audio track"}, addInstrument_{"Add MIDI track"},
        import_{"Import audio\xe2\x80\xa6"};
    void layoutEmptyState();
    void selectTrack(core::Id trackId);
    TrackHeader* headerFor(core::Id channel) const noexcept;
    const PluginSources* pluginSources_ = nullptr;
    // Take lanes and comping (screens/comping.md): lanes under a track's row, swipes, boundaries.
    TakeLanes takes_{theme_, peaks_, *this, view_};
    TakeLanes::Row takeRow(int row) const; // a track row, for TakeLanes
    // What a screen reader finds (arrange/ArrangeAccess.cpp, 11.3): the markers, and
    // each track's lane as a list of its clips on screen, its take lanes after it.
    std::vector<AccessibleItem> accessibleItems();
    // A reader pressed a clip (or asked for its menu): as a click on it.
    void pressForReader(const ClipRef& ref, bool menu);
    AccessibleItems access_{*this, "Lanes", [this] { return accessibleItems(); }};
};

} // namespace northlight::ui
