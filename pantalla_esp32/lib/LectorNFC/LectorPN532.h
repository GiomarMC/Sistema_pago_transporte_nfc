// Lector NFC PN532 conectado directamente a la ESP32 por I2C (interruptor del
// módulo en I2C: 1 en ON, 2 en OFF). Cableado: SDA, SCL e IRQ; ver README.
//
// Los comandos nativos del NTAG215 (PWD_AUTH, FAST_READ, READ_CNT) van con
// InCommunicateThru y las escrituras con InDataExchange (WRITE 0xA2), igual que
// tarjeta/ntag215.py con el PN532 que lleva dentro el ACR122U.
#pragma once
#include <Wire.h>

#include "LectorNFC.h"

class LectorPN532 : public LectorNFC {
 public:
  LectorPN532(TwoWire &bus, int8_t sda, int8_t scl, uint8_t irq)
      : bus_(bus), sda_(sda), scl_(scl), irq_(irq) {}

  // Despierta el PN532 y lo configura. Se puede repetir si deja de responder.
  bool iniciar();
  bool conectado() const { return conectado_; }
  // "PN532 v1.6" tras iniciar() correctamente
  const String &version() const { return version_; }

  bool esperarTarjeta(uint32_t ms, uint8_t uid[10], size_t &lenUid) override;
  bool comando(const uint8_t *cmd, size_t lenCmd, uint8_t *resp, size_t &lenResp) override;
  bool escribir(uint8_t pagina, const uint8_t *datos, size_t paginas) override;
  void terminar() override;
  bool retirada(uint32_t ms) override;
  // InDataExchange con una tarjeta ISO 14443-4. No soporta respuestas encadenadas (bit MI del
  // PN532): se tratan como error. Acepta APDU de hasta MAX_APDU bytes y respuestas de hasta 95.
  bool transmitir(const uint8_t *apdu, size_t lenApdu, uint8_t *resp, size_t &lenResp) override;
  uint8_t sak() const override { return sak_; }
  // ATS de la última tarjeta ISO 14443-4 activada (empieza por TL, el byte de longitud);
  // 0 si no tiene. Se trunca a MAX_ATS bytes.
  const uint8_t *ats(size_t &len) const {
    len = lenAts_;
    return ats_;
  }

  static constexpr size_t MAX_APDU = 80;
  static constexpr size_t MAX_ATS = 20;

 private:
  // Envía un comando al PN532 y devuelve en `resp` los datos de su respuesta
  // (sin el código de respuesta). -1 si el PN532 no responde: queda desconectado.
  int intercambiar(const uint8_t *cmd, size_t n, uint8_t *resp, size_t max, uint32_t espera);
  bool enviarTrama(const uint8_t *cmd, size_t n);
  // Espera a que el PN532 tenga datos (IRQ baja) y lee `n` bytes tras el de estado
  bool leerListo(uint8_t *buf, size_t n, uint32_t espera);
  void abortar();  // cancela el comando en curso
  // Busca una tarjeta (InListPassiveTarget). 1 = hay, 0 = no hay, -1 = PN532 caído
  int activar(uint8_t uid[10], size_t &lenUid);
  // Apaga y enciende el campo: la tarjeta se reinicia y pierde la autenticación
  bool reiniciarCampo();
  bool reactivar();

  TwoWire &bus_;
  int8_t sda_, scl_;
  uint8_t irq_;
  bool conectado_ = false;
  // Sondeos seguidos sin tarjeta desde el último cobro: retirada() pide FALTAS_RETIRADA (#246)
  uint8_t faltas_ = 0;
  String version_;
  // Datos de la última activación (InListPassiveTarget)
  uint8_t tg_ = 1, sak_ = 0;
  uint8_t ats_[MAX_ATS] = {0};
  size_t lenAts_ = 0;
};
