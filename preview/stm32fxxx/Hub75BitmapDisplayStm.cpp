#include "preview/stm32fxxx/Hub75BitmapDisplayStm.hpp"
#include "hal/interfaces/Gpio.hpp"
#include "hal_st/stm32fxxx/GpioStm.hpp"
#include "infra/event/EventDispatcher.hpp"
#include "infra/util/ReallyAssert.hpp"
#include "preview/interfaces/BitmapCanvas.hpp"
#include "preview/interfaces/BitmapPainter.hpp"
#include "services/tracer/GlobalTracer.hpp"

namespace hal
{
    namespace
    {
        constexpr uint32_t maxSwapWaitSpins = 2'000'000;
    }

    Hub75BitmapDisplayStm::Hub75BitmapDisplayStm(infra::Hub75Bitmap& bitmap, hal::DmaStm& dma)
        : bitmap(bitmap)
        , dma(dma)
    {
        outputEnable.SetPulse(50, 100);
        timerPwmOutputEnable.StartTimer();
        outputEnable.Start();

        TIM8->DIER |= TIM_DIER_UDE;
        timerDisplay.Start([this]()
            {
                DisplayStep();
            });
    }

    void Hub75BitmapDisplayStm::Paint(services::View& view, infra::Region region, infra::Function<void()> onDone)
    {
        really_assert(!pendingPaint);

        // The inactive buffer is still waiting to be swapped in, so it can't be reused yet
        if (waitingForSwap)
            pendingPaint.emplace(PendingPaint{ view, region, onDone });
        else
            DrawAndRequestSwap(view, region, onDone);
    }

    infra::Bitmap& Hub75BitmapDisplayStm::DrawingBitmap()
    {
        return bitmap;
    }

    void Hub75BitmapDisplayStm::BeginFrame()
    {
        // The interrupt clears swapRequested once the swap is done; until then the drawing buffer is the frame that is about to be shown
        // Bounded, so a stalled scan can't hang the firmware; a scan normally takes about 3 ms
        for (uint32_t spins = 0; swapRequested && spins != maxSwapWaitSpins; ++spins)
        {
        }

        if (waitingForSwap)
            SwapDone();

        bitmap.Clear();
    }

    void Hub75BitmapDisplayStm::PresentFrame(infra::Function<void()> onDone)
    {
        paintDone = onDone;
        waitingForSwap = true;
        swapRequested = true;
    }

    void Hub75BitmapDisplayStm::DrawAndRequestSwap(services::View& view, infra::Region region, infra::Function<void()> onDone)
    {
        bitmap.Clear();
        hal::BitmapPainterCanonical painter;
        services::BitmapCanvas canvas(bitmap, painter);
        view.Paint(canvas, region);
        painter.WaitUntilDrawingFinished();

        PresentFrame(onDone);
    }

    void Hub75BitmapDisplayStm::SwapDone()
    {
        waitingForSwap = false;

        auto onDone = paintDone;
        paintDone = nullptr;
        if (onDone)
            onDone();

        if (pendingPaint)
        {
            auto next = *pendingPaint;
            pendingPaint = std::nullopt;
            DrawAndRequestSwap(next.view, next.region, next.onDone);
        }
    }

    void Hub75BitmapDisplayStm::SetAddress()
    {
        a.Set((block & 1) != 0);
        b.Set((block & 2) != 0);
        c.Set((block & 4) != 0);
        d.Set((block & 8) != 0);
    }

    void Hub75BitmapDisplayStm::DisplayStep()
    {
        goe.ResetConfig();
        goe.Config(hal::PinConfigType::output, true);

        SetAddress();

        // A transfer error leaves error flags set and the stream disabled; without clearing them the stream never starts again and the panel stays dark
        DMA2->LIFCR = DMA_LIFCR_CFEIF1 | DMA_LIFCR_CDMEIF1 | DMA_LIFCR_CTEIF1 | DMA_LIFCR_CHTIF1 | DMA_LIFCR_CTCIF1;

        auto blockRange = infra::Head(infra::DiscardHead(infra::MakeConst(bitmap.displayBuffer), block * blockSize), blockSize);

        channel.StartTransmit(blockRange);
        timerTransmit.Start();
    }

    void Hub75BitmapDisplayStm::TransferComplete()
    {
        timerTransmit.Stop();

        lat.Set(true);
        lat.Set(false);

        ++block;
        if (block == blockCount)
        {
            block = 0;

            if (swapRequested)
            {
                bitmap.SwapBuffers();
                swapRequested = false;
                infra::EventDispatcher::Instance().Schedule([this]()
                    {
                        SwapDone();
                    });
            }
        }

        goe.ResetConfig();
        goe.ConfigPeripheral(hal::PinConfigTypeStm::timerChannel1, 1);
    }

    Hub75EBitmapDisplayStm::Hub75EBitmapDisplayStm(infra::Hub75Bitmap& bitmap, hal::DmaStm& dma)
        : Hub75BitmapDisplayStm(bitmap, dma)
    {
        blockCount = 32;
        blockSize = static_cast<uint16_t>(bitmap.buffer.size() / blockCount);
    }

    void Hub75EBitmapDisplayStm::SetAddress()
    {
        Hub75BitmapDisplayStm::SetAddress();

        e.Set((block & 16) != 0);
    }
}
