#include "oled_display.h"
#include "aprs_tracker.h"
#include "afsk_modem.h"
#include "ble_console.h"
#include "wifi_portal.h"
#include <Wire.h>
#include <U8g2lib.h>

OledDisplay Oled;

OledDisplay::OledDisplay() {
    _msgLine1[0] = '\0';
    _msgLine2[0] = '\0';
    _rxLine1[0]  = '\0';
    _rxLine2[0]  = '\0';
}

OledDisplay::~OledDisplay() {
    teardown();
}

void OledDisplay::teardown() {
    if (_u8g2) {
        delete _u8g2;
        _u8g2 = nullptr;
    }
    _detected = false;
    _i2cAddr = 0;
    _activeType = OLED_DISABLED;
}

bool OledDisplay::begin() {
    const TrackerConfig& cfg = Tracker.config();
    teardown();

    if (cfg.oledType == OLED_DISABLED) {
        Wire.end();
        Serial.println(F("[OLED] Desactivada por configuracion."));
        return false;
    }

    Wire.begin(MT_OLED_SDA_PIN, MT_OLED_SCL_PIN, 400000);
    Wire.setTimeOut(50);

    // Sondear dirección I2C estándar (0x3C o 0x3D) antes de inicializar U8g2
    static const uint8_t addrs[2] = { 0x3C, 0x3D };
    uint8_t found = 0;
    for (uint8_t a : addrs) {
        Wire.beginTransmission(a);
        if (Wire.endTransmission() == 0) {
            found = a;
            break;
        }
    }

    if (found == 0) {
        Serial.printf("[OLED] No detectada en I2C SDA=IO%d SCL=IO%d (0x3C/0x3D). Modo sin pantalla.\n",
                      MT_OLED_SDA_PIN, MT_OLED_SCL_PIN);
        Wire.end();
        return false;
    }

    const u8g2_cb_t* rot = cfg.oledRotate180 ? U8G2_R2 : U8G2_R0;
    if (cfg.oledType == OLED_130_SH1106) {
        _u8g2 = new U8G2_SH1106_128X64_NONAME_F_HW_I2C(rot, U8X8_PIN_NONE);
    } else {
        _u8g2 = new U8G2_SSD1306_128X64_NONAME_F_HW_I2C(rot, U8X8_PIN_NONE);
    }

    _u8g2->setI2CAddress(found << 1);
    _u8g2->begin();
    _u8g2->setFontMode(1);
    _u8g2->setContrast(180);

    _i2cAddr = found;
    _detected = true;
    _activeType = cfg.oledType;
    _activeRot180 = cfg.oledRotate180;
    _dirty = true;

    Serial.printf("[OLED] %s detectada en 0x%02X (SDA=IO%d SCL=IO%d%s)\n",
                  cfg.oledType == OLED_130_SH1106 ? "1.3\" SH1106" : "0.96\" SSD1306",
                  found, MT_OLED_SDA_PIN, MT_OLED_SCL_PIN,
                  cfg.oledRotate180 ? ", Rot 180" : "");

    render();
    return true;
}

void OledDisplay::onEvent(const char* eventLine) {
    if (!eventLine || eventLine[0] == '\0') return;

    if (strncmp(eventLine, "[MSG] ", 6) == 0) {
        // "[MSG] LU1XYZ-9: Hola!"
        const char* p = eventLine + 6;
        const char* colon = strchr(p, ':');
        _hasMsg = true;
        _unreadMsgs++;
        if (colon) {
            char from[14];
            size_t len = (size_t)(colon - p);
            if (len >= sizeof(from)) len = sizeof(from) - 1;
            memcpy(from, p, len);
            from[len] = '\0';
            const char* body = colon + 1;
            while (*body == ' ') body++;
            snprintf(_msgLine1, sizeof(_msgLine1), "MSG %s (%u)", from, (unsigned)_unreadMsgs);
            strlcpy(_msgLine2, body, sizeof(_msgLine2));
        } else {
            strlcpy(_msgLine1, "MSG RECIBIDO", sizeof(_msgLine1));
            strlcpy(_msgLine2, p, sizeof(_msgLine2));
        }
        _dirty = true;
    } else if (strncmp(eventLine, "[TX-MSG", 7) == 0) {
        // "[TX-MSG id:01] -> LU1XYZ: Hola"
        const char* arrow = strstr(eventLine, "-> ");
        _hasMsg = true;
        if (arrow) {
            const char* p = arrow + 3;
            const char* colon = strchr(p, ':');
            if (colon) {
                char to[14];
                size_t len = (size_t)(colon - p);
                if (len >= sizeof(to)) len = sizeof(to) - 1;
                memcpy(to, p, len);
                to[len] = '\0';
                const char* body = colon + 1;
                while (*body == ' ') body++;
                snprintf(_msgLine1, sizeof(_msgLine1), "TX->%s [WAIT]", to);
                strlcpy(_msgLine2, body, sizeof(_msgLine2));
            }
        }
        _dirty = true;
    } else if (strncmp(eventLine, "[ACK] ", 6) == 0) {
        // "[ACK] LU1XYZ confirmo mensaje (id:01)"
        const char* p = eventLine + 6;
        const char* sp = strchr(p, ' ');
        char who[14] = "";
        if (sp) {
            size_t len = (size_t)(sp - p);
            if (len >= sizeof(who)) len = sizeof(who) - 1;
            memcpy(who, p, len);
            who[len] = '\0';
        }
        snprintf(_msgLine1, sizeof(_msgLine1), "ACK OK: %s", who);
        _hasMsg = true;
        _dirty = true;
    } else if (strncmp(eventLine, "[MSG-TIMEOUT]", 13) == 0) {
        strlcpy(_msgLine1, "MSG SIN ACK (TIMEOUT)", sizeof(_msgLine1));
        _hasMsg = true;
        _dirty = true;
    } else if (strncmp(eventLine, "[RX] ", 5) == 0) {
        // "[RX] LU1ABC-9>APRS: ..."
        const char* p = eventLine + 5;
        const char* gt = strchr(p, '>');
        const char* colon = strchr(p, ':');
        _hasLastRx = true;
        if (gt && colon && colon > gt) {
            char src[14];
            size_t len = (size_t)(gt - p);
            if (len >= sizeof(src)) len = sizeof(src) - 1;
            memcpy(src, p, len);
            src[len] = '\0';
            snprintf(_rxLine1, sizeof(_rxLine1), "RX %s:", src);
            strlcpy(_rxLine2, colon + 1, sizeof(_rxLine2));
        } else {
            strlcpy(_rxLine1, "RX PAQUETE:", sizeof(_rxLine1));
            strlcpy(_rxLine2, p, sizeof(_rxLine2));
        }
        _dirty = true;
    } else if (strncmp(eventLine, "[SOS]", 5) == 0 || strncmp(eventLine, "[TX-BCN", 7) == 0) {
        _dirty = true;
    }
}

void OledDisplay::update() {
    if (!_detected || !_u8g2) return;

    // Prioridad absoluta RF: no enviar tráfico I2C mientras se transmite AFSK
    if (Modem.isTransmitting()) return;

    uint32_t now = millis();
    if (_dirty || (now - _lastDrawMs >= 500UL)) {
        _lastDrawMs = now;
        _dirty = false;
        render();
    }
}

void OledDisplay::render() {
    if (!_u8g2) return;

    const TrackerConfig& cfg = Tracker.config();
    const GpsStatus& g = Tracker.gps();
    char callFull[14];
    Tracker.formatMyFullCall(callFull, sizeof(callFull));

    _u8g2->clearBuffer();

    // Pantalla dedicada de Emergencia SOS
    if (Tracker.isSosActive()) {
        _u8g2->setDrawColor(1);
        _u8g2->drawBox(0, 0, 128, 13);
        _u8g2->setDrawColor(0);
        _u8g2->setFont(u8g2_font_6x10_tr);
        _u8g2->drawStr(8, 10, "!!! SOS ACTIVO !!!");
        _u8g2->setDrawColor(1);

        char buf[30];
        snprintf(buf, sizeof(buf), "%s  TX:%lu", callFull, (unsigned long)Modem.getTxPacketCount());
        _u8g2->drawStr(0, 24, buf);

        _u8g2->setFont(u8g2_font_5x7_tr);
        snprintf(buf, sizeof(buf), "LAT: %.5f", Tracker.getCurrentLat());
        _u8g2->drawStr(0, 35, buf);
        snprintf(buf, sizeof(buf), "LON: %.5f  %dm", Tracker.getCurrentLon(), (int)Tracker.getCurrentAlt());
        _u8g2->drawStr(0, 44, buf);
        snprintf(buf, sizeof(buf), "GPS:%s (%u sat)", g.validFix ? "FIX" : "BUSC", (unsigned)g.satellites);
        _u8g2->drawStr(0, 53, buf);
        _u8g2->drawStr(0, 63, "Mantener SOS 3s=CANCEL");
        _u8g2->sendBuffer();
        return;
    }

    // 1. Barra superior invertida (y=0..10): Indicativo + Estado (WIFI / MSG / BLE / RF)
    _u8g2->setDrawColor(1);
    _u8g2->drawBox(0, 0, 128, 11);
    _u8g2->setDrawColor(0);
    _u8g2->setFont(u8g2_font_6x10_tr);
    _u8g2->drawStr(2, 9, callFull);

    const char* badge = "RF";
    if (Portal.isActive())      badge = "WIFI";
    else if (_unreadMsgs > 0)   badge = "MSG!";
    else if (Ble.isConnected()) badge = "BLE";
    else if (Modem.isCarrierDetected()) badge = "DCD";

    int bw = _u8g2->getStrWidth(badge);
    _u8g2->drawStr(126 - bw, 9, badge);
    _u8g2->setDrawColor(1);

    // 2. Línea GPS / Velocidad / Rumbo (y=20)
    char line[32];
    _u8g2->setFont(u8g2_font_6x10_tr);
    if (!cfg.useGps) {
        snprintf(line, sizeof(line), "POS:FIJA   Alt:%dm", (int)Tracker.getCurrentAlt());
    } else if (g.validFix) {
        snprintf(line, sizeof(line), "GPS:%us %2.0fkm/h %03ud",
                 (unsigned)g.satellites, g.speedKmh, (unsigned)(g.courseDeg % 360));
    } else {
        snprintf(line, sizeof(line), "GPS:BUSCANDO (%us)", (unsigned)g.satellites);
    }
    _u8g2->drawStr(0, 20, line);

    // 3. Coordenadas + Altitud (y=29, fuente 5x7 para caber completo en 128px)
    _u8g2->setFont(u8g2_font_5x7_tr);
    snprintf(line, sizeof(line), "%.4f,%.4f %dm",
             Tracker.getCurrentLat(), Tracker.getCurrentLon(), (int)Tracker.getCurrentAlt());
    _u8g2->drawStr(0, 29, line);

    // 4. Contadores TX / RX + Vúmetro Audio RX (y=39)
    uint8_t aud = Modem.getRxAudioLevel();
    snprintf(line, sizeof(line), "TX:%lu RX:%lu A:%2u%%",
             (unsigned long)Modem.getTxPacketCount(),
             (unsigned long)Modem.getRxPacketCount(),
             (unsigned)aud);
    _u8g2->drawStr(0, 39, line);

    // Mini barra de audio a la derecha (x=96..127, y=33..39)
    _u8g2->drawFrame(98, 33, 30, 6);
    int fillW = (aud * 26) / 100;
    if (fillW > 26) fillW = 26;
    if (fillW > 0) _u8g2->drawBox(100, 35, fillW, 2);

    // Separador horizontal
    _u8g2->drawHLine(0, 42, 128);

    // 5. Zona inferior (2 líneas, y=52 y y=62): WiFi Portal / Mensajes APRS / Último RX / BLE
    if (Portal.isActive()) {
        snprintf(line, sizeof(line), "AP:%s", Portal.getApSsid());
        _u8g2->drawStr(0, 52, line);
        _u8g2->drawStr(0, 62, "WEB: http://192.168.4.1");
    } else if (_hasMsg) {
        _u8g2->drawStr(0, 52, _msgLine1);
        _u8g2->drawStr(0, 62, _msgLine2);
    } else if (_hasLastRx) {
        _u8g2->drawStr(0, 52, _rxLine1);
        _u8g2->drawStr(0, 62, _rxLine2);
    } else {
        snprintf(line, sizeof(line), "BLE: MT-APRS-%s", cfg.callsign);
        _u8g2->drawStr(0, 52, line);
        snprintf(line, sizeof(line), "%s | BOOT=Bcn 3s=WiFi",
                 cfg.smartBeacon ? "SmartBcn:ON" : "Bcn:Fijo");
        _u8g2->drawStr(0, 62, line);
    }

    _u8g2->sendBuffer();
}
