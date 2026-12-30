#include "ui/timeline/WaveformPainter.h"

namespace northlight::ui
{

namespace
{
#if JUCE_WINDOWS
constexpr bool canBatch = true; // Direct2D
#else
constexpr bool canBatch = false; // slower in the software renderer
#endif

// In device pixels. A batch fills the pixels whose centres are in a rectangle, so an edge
// just past the whole pixel fills the same ones whatever the rounding. The extra size
// keeps a one-pixel rectangle from rounding to less than one, which is not batched.
constexpr float nudge = 1.0f / 16.0f, extra = 1.0f / 32.0f;
} // namespace

WaveformBatch::WaveformBatch(juce::Graphics& g, const WaveformStyle& style, int columns)
    : g_(g), lit_(style.lit), dim_(style.dim), scale_(g.getInternalContext().getPhysicalPixelScaleFactor()),
      batched_(canBatch && columns >= worthBatching && scale_ >= 1.0f && scale_ == std::floor(scale_))
{
}

void WaveformBatch::add(int x, float top, float height, bool lit)
{
    if (!batched_)
    {
        g_.setColour(lit ? lit_ : dim_);
        g_.fillRect(static_cast<float>(x), top, 1.0f, height);
        return;
    }
    const float from = top * scale_, to = (top + height) * scale_;
    const float solidFrom = std::ceil(from), solidTo = std::floor(to);
    if (solidFrom > solidTo) // within one pixel
    {
        addPixels(x, solidTo, 1.0f, to - from, lit);
        return;
    }
    addPixels(x, solidFrom, solidTo - solidFrom, 1.0f, lit);
    addPixels(x, solidFrom - 1.0f, 1.0f, solidFrom - from, lit);
    addPixels(x, solidTo, 1.0f, to - solidTo, lit);
}

void WaveformBatch::addPixels(int x, float y, float height, float cover, bool lit)
{
    const int level = juce::roundToInt(cover * static_cast<float>(levels));
    if (level <= 0 || height <= 0.0f)
        return;
    pixels_[lit ? 0 : 1][static_cast<size_t>(level - 1)].addWithoutMerging(
        {static_cast<float>(x) + nudge / scale_,
         (y + nudge) / scale_,
         1.0f + extra / scale_,
         (height + extra) / scale_});
}

void WaveformBatch::flush()
{
    for (size_t k = 0; k < pixels_.size(); ++k)
        for (size_t i = 0; i < pixels_[k].size(); ++i)
            if (auto& list = pixels_[k][i]; !list.isEmpty())
            {
                g_.setColour(
                    (k == 0 ? lit_ : dim_)
                        .withMultipliedAlpha(static_cast<float>(i + 1) / static_cast<float>(levels)));
                g_.fillRectList(list);
                list.clear();
            }
}

} // namespace northlight::ui
