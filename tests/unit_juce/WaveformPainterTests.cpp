// A wide waveform's batched columns look like the soft-edged fills a narrow one has.

#include "ui/timeline/WaveformPainter.h"

#include <catch2/catch_test_macros.hpp>

#include <cmath>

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
        const juce::Image::BitmapData a(batched, juce::Image::BitmapData::readOnly);
        const juce::Image::BitmapData b(singles, juce::Image::BitmapData::readOnly);
        int most = 0;
        for (int y = 0; y < batched.getHeight(); ++y)
            for (int x = 0; x < batched.getWidth(); ++x)
                most = std::max(most,
                                std::abs(static_cast<int>(a.getPixelColour(x, y).getAlpha()) -
                                         static_cast<int>(b.getPixelColour(x, y).getAlpha())));
        INFO(scale);
        if (scale == std::floor(scale))
            CHECK(most <= 18); // half a level of coverage, and rounding
        else
            CHECK(most == 0); // the same fills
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
        const juce::Image::BitmapData a(whole, juce::Image::BitmapData::readOnly);
        const juce::Image::BitmapData b(strip, juce::Image::BitmapData::readOnly);
        int most = 0;
        // Inside the strip: its outermost pixels are shared with its neighbours.
        for (int x = juce::roundToInt(101.0f * scale); x < juce::roundToInt(107.0f * scale); ++x)
            for (int y = 0; y < whole.getHeight(); ++y)
                most = std::max(most,
                                std::abs(static_cast<int>(a.getPixelColour(x, y).getAlpha()) -
                                         static_cast<int>(b.getPixelColour(x, y).getAlpha())));
        INFO(scale);
        CHECK(most <= 18);
    }
}
