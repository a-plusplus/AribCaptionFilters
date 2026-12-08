// AribDecoder.cpp
#include "AribDecoder.h"
#include "CaptionLog.h"
#include <aribcaption/aribcaption.hpp>
#include <algorithm>
#include <utility>
#include <vector>

namespace
{
    void ConvertStraightRgbaToPremulBgra(const aribcaption::Image& src, SubBitmapRect& dst)
    {
        dst.size = { src.width, src.height };
        dst.pitch = src.width * 4;
        dst.pixels.resize(static_cast<size_t>(dst.pitch) * static_cast<size_t>(src.height), 0);

        for (int y = 0; y < src.height; ++y)
        {
            const uint8_t* srcRow = src.bitmap.data() + static_cast<size_t>(y) * static_cast<size_t>(src.stride);
            uint8_t* dstRow = dst.pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(dst.pitch);
            for (int x = 0; x < src.width; ++x)
            {
                const uint8_t r = srcRow[x * 4 + 0];
                const uint8_t g = srcRow[x * 4 + 1];
                const uint8_t b = srcRow[x * 4 + 2];
                const uint8_t a = srcRow[x * 4 + 3];
                if (a == 0)
                {
                    dstRow[x * 4 + 0] = 0;
                    dstRow[x * 4 + 1] = 0;
                    dstRow[x * 4 + 2] = 0;
                    dstRow[x * 4 + 3] = 0;
                }
                else if (a == 255)
                {
                    dstRow[x * 4 + 0] = b;
                    dstRow[x * 4 + 1] = g;
                    dstRow[x * 4 + 2] = r;
                    dstRow[x * 4 + 3] = 255;
                }
                else
                {
                    dstRow[x * 4 + 0] = static_cast<uint8_t>((static_cast<int>(b) * a + 127) / 255);
                    dstRow[x * 4 + 1] = static_cast<uint8_t>((static_cast<int>(g) * a + 127) / 255);
                    dstRow[x * 4 + 2] = static_cast<uint8_t>((static_cast<int>(r) * a + 127) / 255);
                    dstRow[x * 4 + 3] = a;
                }
            }
        }
    }
}

CAribDecoder::CAribDecoder() = default;

CAribDecoder::~CAribDecoder()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    ClearCachedFrameLocked();
    m_renderer.reset();
    m_decoder.reset();
    m_context.reset();
}

void CAribDecoder::ClearCachedFrameLocked()
{
    if (m_cachedFrame != nullptr)
    {
        m_cachedFrame->Release();
        m_cachedFrame = nullptr;
    }
    m_cachedOutputRect = { 0, 0, 0, 0 };
}

bool CAribDecoder::Initialize(DWORD profile, bool combineBitmaps)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    ClearCachedFrameLocked();
    m_renderer.reset();
    m_decoder.reset();
    m_context.reset();
    m_initialized = false;
    m_combineBitmaps = combineBitmaps;
    m_frameWidth = 0;
    m_frameHeight = 0;

    m_context = std::make_unique<aribcaption::Context>();
    m_context->SetLogcatCallback([](aribcaption::LogLevel level, const char* message) {
        if (level == aribcaption::LogLevel::kError || level == aribcaption::LogLevel::kWarning)
        {
            CaptionLog("[libaribcaption][%s] %s",
                       level == aribcaption::LogLevel::kError ? "ERR" : "WRN",
                       message ? message : "");
        }
    });

    m_decoder = std::make_unique<aribcaption::Decoder>(*m_context);
    const aribcaption::Profile aribProfile =
        (profile == 1) ? aribcaption::Profile::kProfileC : aribcaption::Profile::kProfileA;

    if (!m_decoder->Initialize(aribcaption::EncodingScheme::kARIB_STD_B24_JIS,
                               aribcaption::CaptionType::kCaption,
                               aribProfile,
                               aribcaption::LanguageId::kFirst))
    {
        CaptionLog("CAribDecoder: Decoder::Initialize failed");
        m_decoder.reset();
        m_context.reset();
        return false;
    }

    m_renderer = std::make_unique<aribcaption::Renderer>(*m_context);
    if (!m_renderer->Initialize(aribcaption::CaptionType::kCaption,
                                aribcaption::FontProviderType::kDirectWrite,
                                aribcaption::TextRendererType::kDirectWrite))
    {
        CaptionLog("CAribDecoder: Renderer::Initialize (DirectWrite) failed");
        m_renderer.reset();
        m_decoder.reset();
        m_context.reset();
        return false;
    }

    // EVR-CP は combineBitmaps=true を要求するため、領域結合を合わせる
    m_renderer->SetMergeRegionImages(m_combineBitmaps);
    // 先読みサンプル（6〜7秒）や一時停止を考慮して 60 秒分保持
    m_renderer->SetStoragePolicy(aribcaption::CaptionStoragePolicy::kUpperLimitDuration, 60000);
    // デフォルト日本語フォントフォールバック（Windows 標準フォント）
    m_renderer->SetDefaultFontFamily({ "BIZ UDGothic", "Yu Gothic", "Meiryo", "MS Gothic" }, false);

    m_initialized = true;
    CaptionLog("CAribDecoder: initialized OK (profile=%lu, DirectWrite, mergeRegions=%d)",
               profile, m_combineBitmaps ? 1 : 0);
    return true;
}

void CAribDecoder::SetCombineBitmaps(bool combine)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_combineBitmaps != combine)
    {
        m_combineBitmaps = combine;
        if (m_renderer)
        {
            m_renderer->SetMergeRegionImages(combine);
            ClearCachedFrameLocked();
        }
    }
}

void CAribDecoder::FeedPes(const BYTE* data, size_t length, int64_t ptsMs)
{
    if (data == nullptr || length == 0)
    {
        return;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_initialized || !m_decoder || !m_renderer)
    {
        return;
    }

    aribcaption::DecodeResult result;
    const aribcaption::DecodeStatus status = m_decoder->Decode(data, length, ptsMs, result);
    if (status == aribcaption::DecodeStatus::kGotCaption && result.caption)
    {
        ++m_decodedCaptions;
        if (m_decodedCaptions <= 10 || (m_decodedCaptions % 50) == 0)
        {
            CaptionLog("CAribDecoder: decoded caption #%lld at pts=%lld ms (wait=%lld ms, text='%s')",
                       static_cast<long long>(m_decodedCaptions),
                       static_cast<long long>(result.caption->pts),
                       static_cast<long long>(result.caption->wait_duration),
                       result.caption->text.c_str());
        }
        m_renderer->AppendCaption(std::move(*result.caption));
    }
    else if (status == aribcaption::DecodeStatus::kError)
    {
        CaptionLog("CAribDecoder: Decode error at pts=%lld ms (len=%u)",
                   static_cast<long long>(ptsMs), static_cast<unsigned int>(length));
    }
}

CSubRenderFrame* CAribDecoder::RenderAt(int64_t ptsMs, const RECT& outputRect)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_initialized || !m_renderer)
    {
        return nullptr;
    }

    const int frameW = (std::max)(static_cast<int>(outputRect.right - outputRect.left), 16);
    const int frameH = (std::max)(static_cast<int>(outputRect.bottom - outputRect.top), 16);

    bool sizeChanged = false;
    if (frameW != m_frameWidth || frameH != m_frameHeight)
    {
        m_frameWidth = frameW;
        m_frameHeight = frameH;
        m_renderer->SetFrameSize(frameW, frameH);
        ClearCachedFrameLocked();
        sizeChanged = true;
    }

    const bool rectOffsetChanged =
        (m_cachedFrame != nullptr &&
         (m_cachedOutputRect.left != outputRect.left || m_cachedOutputRect.top != outputRect.top));

    if (!sizeChanged && !rectOffsetChanged)
    {
        const aribcaption::RenderStatus tryStatus = m_renderer->TryRender(ptsMs);
        if (tryStatus == aribcaption::RenderStatus::kNoImage ||
            tryStatus == aribcaption::RenderStatus::kError)
        {
            ClearCachedFrameLocked();
            return nullptr;
        }
        if (tryStatus == aribcaption::RenderStatus::kGotImageUnchanged && m_cachedFrame != nullptr)
        {
            m_cachedFrame->AddRef();
            return m_cachedFrame;
        }
    }

    aribcaption::RenderResult renderRes;
    const aribcaption::RenderStatus status = m_renderer->Render(ptsMs, renderRes);
    if (status == aribcaption::RenderStatus::kNoImage ||
        status == aribcaption::RenderStatus::kError ||
        renderRes.images.empty())
    {
        ClearCachedFrameLocked();
        return nullptr;
    }

    if (status == aribcaption::RenderStatus::kGotImageUnchanged &&
        !sizeChanged && !rectOffsetChanged && m_cachedFrame != nullptr)
    {
        m_cachedFrame->AddRef();
        return m_cachedFrame;
    }

    std::vector<SubBitmapRect> bitmaps;
    bitmaps.reserve(renderRes.images.size());
    for (const auto& img : renderRes.images)
    {
        if (img.width <= 0 || img.height <= 0 || img.bitmap.empty())
        {
            continue;
        }
        SubBitmapRect rect;
        rect.id = ++m_nextBitmapId;
        rect.position = { outputRect.left + img.dst_x, outputRect.top + img.dst_y };
        ConvertStraightRgbaToPremulBgra(img, rect);
        bitmaps.push_back(std::move(rect));
    }

    if (bitmaps.empty())
    {
        ClearCachedFrameLocked();
        return nullptr;
    }

    ClearCachedFrameLocked();
    m_cachedFrame = new CSubRenderFrame(outputRect, outputRect, std::move(bitmaps));
    m_cachedOutputRect = outputRect;
    m_cachedFrame->AddRef(); // 呼び出し側へ渡す参照カウント分
    return m_cachedFrame;
}

void CAribDecoder::Flush()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    ClearCachedFrameLocked();
    if (m_decoder)
    {
        m_decoder->Flush();
    }
    if (m_renderer)
    {
        m_renderer->Flush();
    }
}
