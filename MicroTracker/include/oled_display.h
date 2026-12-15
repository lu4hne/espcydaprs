#pragma once

#include <Arduino.h>
#include "config.h"

class U8G2;

class OledDisplay {
public:
    OledDisplay();
    ~OledDisplay();

    // Inicializa o reconfigura el OLED según Tracker.config().oledType / oledRotate180
    bool begin();
    void update();

    // Notificación de eventos del tracker (mensajes, ACKs, paquetes RX, balizas)
    void onEvent(const char* eventLine);
    void showTxNow(const char* txKind = "PAQUETE APRS");
    void clearUnread() { _unreadMsgs = 0; _dirty = true; }

    bool isDetected() const { return _detected; }
    uint8_t getI2cAddr() const { return _i2cAddr; }

private:
    U8G2*    _u8g2 = nullptr;
    uint8_t  _activeType = OLED_DISABLED;
    bool     _activeRot180 = false;
    bool     _detected = false;
    uint8_t  _i2cAddr = 0;
    bool     _dirty = true;
    uint32_t _lastDrawMs = 0;
    uint32_t _lastPageMs = 0;
    uint32_t _txShowUntilMs = 0;
    char     _txKind[24];
    uint8_t  _pageIdx = 0;

    // Último mensaje APRS / último evento para mostrar en la página dedicada
    bool     _hasMsg = false;
    uint16_t _unreadMsgs = 0;
    char     _msgLine1[30];
    char     _msgLine2[64];

    bool     _hasLastRx = false;
    char     _rxLine1[30];
    char     _rxLine2[64];

    void teardown();
    void render();
};

extern OledDisplay Oled;
