// A wide waveform's batched columns look like the soft-edged fills a narrow one has.

#include "ui/timeline/WaveformPainter.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>

using namespace northlight;

namespace
{
constexpr int columns = 300, waveHeight = 48;
const ui::WaveformStyle style{juce::Colours::white.withAlpha(0.9f), juce::Colours::white.withAlpha(0.3f), {}};

ui::WaveColumn columnAt(int x)
{
    const float loud = std::abs(std::sin(static_cast<float>(x) * 0.05f));
    return {-loud * 0.8f, loud * (0.7f + 0.3f * std::sin(static_cast<float>(x) * 1.7f)), 1.0f, x < 200};
}

// The waveform on nothing, as deep as each pixel is covered, its view `offset` in.
template <typename Draw> juce::Image drawn(float scale, int offset, Draw&& draw)
{
    juce::Image image(juce::Image::ARGB,
                      juce::roundToInt(static_cast<float>(columns + 10) * scale),
                      juce::roundToInt(static_cast<float>(waveHeight + 10) * scale),
                      true);
    juce::Graphics g(image);
    g.addTransform(juce::AffineTransform::scale(scale));
    g.setOrigin(offset, offset);
    draw(g);
    return image;
}

juce::Image waveform(float scale, int offset)
{
    return drawn(
        scale,
        offset,
        [](juce::Graphics& g)
        {
            ui::paintWaveform(
                g, {0, 0, columns, waveHeight}, 1, 0, columns, style, [](int, int x) { return columnAt(x); });
        });
}

// How far apart two images are, over the columns [fromX, toX).
struct Difference
{
    int most = 0;
    int pixels = 0; // compared
    int strong = 0; // of them, further apart than half a level of coverage, and rounding
};

Difference difference(const juce::Image& one, const juce::Image& other, int fromX, int toX)
{
    const juce::Image::BitmapData a(one, juce::Image::BitmapData::readOnly);
    const juce::Image::BitmapData b(other, juce::Image::BitmapData::readOnly);
    Difference d;
    for (int y = 0; y < one.getHeight(); ++y)
        for (int x = fromX; x < toX; ++x)
        {
            const int apart = std::abs(static_cast<int>(a.getPixelColour(x, y).getAlpha()) -
                                       static_cast<int>(b.getPixelColour(x, y).getAlpha()));
            d.most = std::max(d.most, apart);
            ++d.pixels;
            d.strong += apart > 18 ? 1 : 0;
        }
    return d;
}

// Without a graphics card, as on a CI machine, Direct2D rounds a fill's own soft edges to
// eighths too. A column that ends between two levels can then round the other way in the
// batch: a whole level apart, on the odd pixel.
void checkAlike(const Difference& d)
{
    CHECK(d.most <= 29);
    CHECK(d.strong <= std::max(2, d.pixels / 1000));
}
} // namespace

TEST_CASE("A wide waveform looks like a soft-edged fill per column", "[ui][waveform]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    for (const float scale : {1.0f, 1.25f, 1.5f, 2.0f, 3.0f})
    {
        const auto batched = waveform(scale, 3);
        const auto singles =
            drawn(scale,
                  3,
                  [](juce::Graphics& g)
                  {
                      for (int x = 0; x < columns; ++x)
                      {
                          const auto c = columnAt(x);
                          const float half = static_cast<float>(waveHeight) * 0.48f;
                          const float top = 24.0f - c.maximum * half;
                          const float bottom = 24.0f - c.minimum * half;
                          g.setColour(c.lit ? style.lit : style.dim);
                          g.fillRect(static_cast<float>(x), top, 1.0f, std::max(1.0f, bottom - top));
                      }
                  });
        const auto apart = difference(batched, singles, 0, batched.getWidth());
        INFO(scale);
        if (scale == std::floor(scale))
            checkAlike(apart);
        else
            CHECK(apart.most == 0); // the same fills
    }
}

TEST_CASE("Repainting a strip of a wide waveform does not show", "[ui][waveform]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    for (const float scale : {1.0f, 1.25f, 1.5f, 2.0f})
    {
        const auto whole = waveform(scale, 0);
        const auto strip = drawn(scale,
                                 0,
                                 [](juce::Graphics& g)
                                 {
                                     ui::paintWaveform(g,
                                                       {0, 0, columns, waveHeight},
                                                       1,
                                                       100,
                                                       108,
                                                       style,
                                                       [](int, int x) { return columnAt(x); });
                                 });
        // Inside the strip: its outermost pixels are shared with its neighbours.
        const auto apart =
            difference(whole, strip, juce::roundToInt(101.0f * scale), juce::roundToInt(107.0f * scale));
        INFO(scale);
        checkAlike(apart);
    }
}
