#pragma once

#include <memory>

#include "fx/ISendFx.h"

namespace rigkit {
namespace audio {

std::unique_ptr<ISendFx> makePassSendFx();
std::unique_ptr<ISendFx> makeSchroederSendFx();
std::unique_ptr<ISendFx> makeBitcrushSendFx();
std::unique_ptr<ISendFx> makeDelaySendFx();
std::unique_ptr<ISendFx> makeExciterSendFx();
std::unique_ptr<ISendFx> makeDriveSendFx();
std::unique_ptr<ISendFx> makePhaserSendFx();
std::unique_ptr<ISendFx> makeHighpassFx();
std::unique_ptr<ISendFx> makeLowpassFx();
std::unique_ptr<ISendFx> makeEllipseFx();
std::unique_ptr<ISendFx> makeLowShelfFx();
std::unique_ptr<ISendFx> makeHighShelfFx();
std::unique_ptr<ISendFx> makeBellFx();
std::unique_ptr<ISendFx> makeWidthFx();
std::unique_ptr<ISendFx> makeLimiterFx();
std::unique_ptr<ISendFx> makeCeilingFx();
std::unique_ptr<ISendFx> makeDeesserFx();
std::unique_ptr<ISendFx> makeRingModFx();

} // namespace audio
} // namespace rigkit
