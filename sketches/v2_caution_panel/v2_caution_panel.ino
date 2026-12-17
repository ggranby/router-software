// Left advisory / caution lights on 74HC595 shift registers, plus the
// glareshield master caution and fire lights. Pro Micro friendly.
//
// Two 74HC595 chips: latch pin 10, clock pin 15, data pin 16.
// Lamp test from the bridge lights every lamp.

#include <Hornet.h>

using namespace Hornet;

Hc595 lamps(10, 15, 16, 2);

Lamp lBleed(LhAdvisory::LBleed, lamps.pin(0));
Lamp rBleed(LhAdvisory::RBleed, lamps.pin(1));
Lamp spdBrk(LhAdvisory::SpdBrk, lamps.pin(2));
Lamp stby(LhAdvisory::Stby, lamps.pin(3));
Lamp lBarRed(LhAdvisory::LBarRed, lamps.pin(4));
Lamp rec(LhAdvisory::Rec, lamps.pin(5));
Lamp lBarGreen(LhAdvisory::LBarGreen, lamps.pin(6));
Lamp xmit(LhAdvisory::Xmit, lamps.pin(7));
Lamp aspjOh(LhAdvisory::AspjOh, lamps.pin(8));
Lamp go(LhAdvisory::Go, lamps.pin(9));
Lamp noGo(LhAdvisory::NoGo, lamps.pin(10));

Lamp masterCaution(FireCaution::MasterCautionLt, lamps.pin(11));
Lamp fireLeft(FireCaution::FireLeftLt, lamps.pin(12));
Lamp fireRight(FireCaution::FireRightLt, lamps.pin(13));
Lamp fireApu(FireCaution::FireApuLt, lamps.pin(14));

Button masterCautionReset(FireCaution::MasterCautionReset, 4);

Panel panel("CAUTION");

void setup() {
  panel.beginRs485(Serial1, 5, 2);   // bus address 5, DE pin 2
  // panel.beginUsb(Serial);
}

void loop() {
  panel.update();
}
