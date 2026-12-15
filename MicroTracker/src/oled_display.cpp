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
    strlcpy(_txKind, "BALIZA APRS", sizeof(_txKind));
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
        _pageIdx = 3;             // Mostrar mensaje inmediatamente (Página 4)
        _lastPageMs = millis() + 3000UL; // Dejarlo visible 6 s antes de rotar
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

void OledDisplay::showTxNow(const char* txKind) {
    if (!_detected || !_u8g2) return;
    if (txKind && txKind[0] != '\0') {
        strlcpy(_txKind, txKind, sizeof(_txKind));
    } else {
        strlcpy(_txKind, "PAQUETE APRS", sizeof(_txKind));
    }
    uint32_t now = millis();
    _txShowUntilMs = now + 1800UL;
    _lastPageMs = _txShowUntilMs; // Retomar rotación normal tras mostrar TX
    _lastDrawMs = now;
    _dirty = false;

    // Dibujar pantalla TX inmediatamente ANTES de activar PTT (cero I2C durante AFSK)
    if (Tracker.isSosActive()) {
        render();
        return;
    }

    char callFull[14];
    Tracker.formatMyFullCall(callFull, sizeof(callFull));

    _u8g2->clearBuffer();
    _u8g2->setDrawColor(1);
    _u8g2->drawBox(0, 0, 128, 13);
    _u8g2->setDrawColor(0);
    _u8g2->setFont(u8g2_font_6x12_tr);
    _u8g2->drawStr(2, 10, callFull);
    _u8g2->drawStr(110, 10, "TX");
    _u8g2->setDrawColor(1);

    // Cartel grande y claro de transmisión
    _u8g2->drawRFrame(6, 17, 116, 26, 4);
    _u8g2->setFont(u8g2_font_7x14B_tr);
    _u8g2->drawStr(20, 35, ">>>  TX  <<<");

    _u8g2->setFont(u8g2_font_6x12_tr);
    _u8g2->drawStr(0, 56, _txKind);
    _u8g2->sendBuffer();
}

void OledDisplay::update() {
    if (!_detected || !_u8g2) return;

    // Prioridad absoluta RF: no enviar tráfico I2C mientras se transmite AFSK
    if (Modem.isTransmitting()) return;

    uint32_t now = millis();

    // Mantener visible la pantalla TX brevemente tras terminar el envío y luego seguir secuencia
    if (_txShowUntilMs != 0) {
        if ((int32_t)(now - _txShowUntilMs) < 0) {
            return;
        }
        _txShowUntilMs = 0;
        _lastPageMs = now;
        _dirty = true;
    }

    uint8_t totalPages = (_hasMsg || _hasLastRx) ? 4 : 3;
    if (_pageIdx >= totalPages) _pageIdx = 0;

    // Rotación automática de pantallas cada 3 segundos (excepto en SOS o Portal WiFi)
    if (!Tracker.isSosActive() && !Portal.isActive() && (int32_t)(now - _lastPageMs) >= 3000L) {
        _lastPageMs = now;
        _pageIdx = (_pageIdx + 1) % totalPages;
        _dirty = true;
    }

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

    // 1. Pantalla fija de Emergencia SOS
    if (Tracker.isSosActive()) {
        _u8g2->setDrawColor(1);
        _u8g2->drawBox(0, 0, 128, 14);
        _u8g2->setDrawColor(0);
        _u8g2->setFont(u8g2_font_7x14B_tr);
        _u8g2->drawStr(4, 12, "!! SOS ACTIVO !!");
        _u8g2->setDrawColor(1);

        char buf[30];
        _u8g2->setFont(u8g2_font_6x12_tr);
        snprintf(buf, sizeof(buf), "%s  TX:%lu", callFull, (unsigned long)Modem.getTxPacketCount());
        _u8g2->drawStr(0, 27, buf);
        snprintf(buf, sizeof(buf), "%.4f, %.4f", Tracker.getCurrentLat(), Tracker.getCurrentLon());
        _u8g2->drawStr(0, 41, buf);
        snprintf(buf, sizeof(buf), "GPS:%s (%u) %dm", g.validFix ? "FIX" : "BUSC", (unsigned)g.satellites, (int)Tracker.getCurrentAlt());
        _u8g2->drawStr(0, 54, buf);
        _u8g2->setFont(u8g2_font_5x7_tr);
        _u8g2->drawStr(0, 63, "Mantener SOS 3s = CANCEL");
        _u8g2->sendBuffer();
        return;
    }

    // 2. Barra superior invertida (y=0..12): Indicativo + Estado + Página
    uint8_t totalPages = (_hasMsg || _hasLastRx) ? 4 : 3;
    _u8g2->setDrawColor(1);
    _u8g2->drawBox(0, 0, 128, 13);
    _u8g2->setDrawColor(0);
    _u8g2->setFont(u8g2_font_6x12_tr);
    _u8g2->drawStr(2, 10, callFull);

    char badge[14];
    if (Portal.isActive())      snprintf(badge, sizeof(badge), "WIFI");
    else if (_unreadMsgs > 0)   snprintf(badge, sizeof(badge), "MSG! %u/%u", _pageIdx + 1, totalPages);
    else if (Ble.isConnected()) snprintf(badge, sizeof(badge), "BLE %u/%u", _pageIdx + 1, totalPages);
    else if (Modem.isCarrierDetected()) snprintf(badge, sizeof(badge), "DCD %u/%u", _pageIdx + 1, totalPages);
    else                        snprintf(badge, sizeof(badge), "RF %u/%u", _pageIdx + 1, totalPages);

    int bw = _u8g2->getStrWidth(badge);
    _u8g2->drawStr(126 - bw, 10, badge);
    _u8g2->setDrawColor(1);

    // 3. Pantalla fija cuando el Portal WiFi está abierto
    if (Portal.isActive()) {
        char buf[32];
        _u8g2->setFont(u8g2_font_7x14B_tr);
        _u8g2->drawStr(0, 29, "PORTAL WIFI ON");
        _u8g2->setFont(u8g2_font_6x12_tr);
        snprintf(buf, sizeof(buf), "AP: %s", Portal.getApSsid());
        _u8g2->drawStr(0, 45, buf);
        _u8g2->drawStr(0, 60, "http://192.168.4.1");
        _u8g2->sendBuffer();
        return;
    }

    char line[36];

    if (_pageIdx == 0) {
        // PÁGINA 1: GPS, Velocidad, Rumbo, Altitud y Coordenadas (fuente grande)
        if (!cfg.useGps) {
            _u8g2->setFont(u8g2_font_7x14B_tr);
            _u8g2->drawStr(0, 29, "POSICION FIJA");
            _u8g2->setFont(u8g2_font_6x12_tr);
            snprintf(line, sizeof(line), "Altitud: %d m", (int)Tracker.getCurrentAlt());
            _u8g2->drawStr(0, 45, line);
        } else if (g.validFix) {
            _u8g2->setFont(u8g2_font_7x14B_tr);
            snprintf(line, sizeof(line), "%3.0f km/h  %03ud", g.speedKmh, (unsigned)(g.courseDeg % 360));
            _u8g2->drawStr(0, 29, line);
            _u8g2->setFont(u8g2_font_6x12_tr);
            snprintf(line, sizeof(line), "GPS:%u sat  %dm", (unsigned)g.satellites, (int)Tracker.getCurrentAlt());
            _u8g2->drawStr(0, 45, line);
        } else {
            _u8g2->setFont(u8g2_font_7x14B_tr);
            _u8g2->drawStr(0, 29, "BUSCANDO GPS...");
            _u8g2->setFont(u8g2_font_6x12_tr);
            snprintf(line, sizeof(line), "Satelites: %u", (unsigned)g.satellites);
            _u8g2->drawStr(0, 45, line);
        }

        _u8g2->setFont(u8g2_font_6x10_tr);
        snprintf(line, sizeof(line), "%.4f, %.4f", Tracker.getCurrentLat(), Tracker.getCurrentLon());
        _u8g2->drawStr(0, 61, line);

    } else if (_pageIdx == 1) {
        // PÁGINA 2: Radio TX/RX, Vúmetro Audio RX y BLE (fuente grande)
        _u8g2->setFont(u8g2_font_7x14B_tr);
        snprintf(line, sizeof(line), "TX:%-4lu RX:%lu",
                 (unsigned long)Modem.getTxPacketCount(),
                 (unsigned long)Modem.getRxPacketCount());
        _u8g2->drawStr(0, 29, line);

        uint8_t aud = Modem.getRxAudioLevel();
        _u8g2->setFont(u8g2_font_6x12_tr);
        snprintf(line, sizeof(line), "Audio RX: %u%%", (unsigned)aud);
        _u8g2->drawStr(0, 42, line);

        // Barra ancha de nivel de audio (124px)
        _u8g2->drawFrame(0, 45, 128, 7);
        int fillW = (aud * 124) / 100;
        if (fillW > 124) fillW = 124;
        if (fillW > 0) _u8g2->drawBox(2, 47, fillW, 3);

        _u8g2->setFont(u8g2_font_6x10_tr);
        if (Ble.isConnected()) {
            _u8g2->drawStr(0, 63, "BLE: CONECTADO OK");
        } else {
            snprintf(line, sizeof(line), "BLE: MT-APRS-%s", cfg.callsign);
            _u8g2->drawStr(0, 63, line);
        }

    } else if (_pageIdx == 2) {
        // PÁGINA 3: Créditos y Versión del Firmware
        _u8g2->setFont(u8g2_font_7x14B_tr);
        _u8g2->drawStr(4, 29, "MicroTracker");
        _u8g2->setFont(u8g2_font_6x12_tr);
        snprintf(line, sizeof(line), "APRS 1200  v%s", MT_FIRMWARE_VERSION);
        _u8g2->drawStr(0, 44, line);
        _u8g2->setFont(u8g2_font_6x10_tr);
        _u8g2->drawStr(0, 56, "by LU4HNE | ESP32-C3");
        _u8g2->drawStr(0, 64, "github/lu4hne");

    } else {
        // PÁGINA 4: Mensajes APRS o Último Paquete RX (2 líneas grandes de texto)
        const char* title = _hasMsg ? _msgLine1 : _rxLine1;
        const char* body  = _hasMsg ? _msgLine2 : _rxLine2;

        _u8g2->setFont(u8g2_font_6x12_tr);
        _u8g2->drawStr(0, 27, title);
        _u8g2->drawHLine(0, 30, 128);

        // Partir cuerpo en 2 líneas de hasta 21 caracteres en fuente 6x12
        char row1[22], row2[22];
        size_t len = strlen(body);
        size_t l1 = (len > 21) ? 21 : len;
        memcpy(row1, body, l1);
        row1[l1] = '\0';
        _u8g2->drawStr(0, 44, row1);

        if (len > 21) {
            size_t rem = len - 21;
            if (rem > 21) rem = 21;
            memcpy(row2, body + 21, rem);
            row2[rem] = '\0';
            _u8g2->drawStr(0, 59, row2);
        }
    }

    _u8g2->sendBuffer();
}
