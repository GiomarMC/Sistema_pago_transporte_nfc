// Reproducción de las trazas APDU de la NTAG 424 DNA (M1-07, #41) contra el controlador C++ (lib/TarjetaTransporte).
// Lo comparten la prueba del ordenador (test_host/test_tarjeta424.cpp) y la de la placa (test_tarjeta424.cpp), para
// que ambas hagan exactamente lo mismo. Sin Arduino ni Unity: cada función devuelve true o rellena `msg` con el motivo.
//
//   - CanalGrabado: un CanalApdu falso que compara cada APDU del controlador con la traza (byte a byte) y devuelve la
//     respuesta grabada, o false si la traza dice "sin respuesta" (tarjeta retirada).
//   - AzarGrabado: entrega los RndA del escenario en orden.
//   - ejecutarEscenario(): corre los pasos C3 y compara error, sw y resultado de cada uno; al final exige que se
//     hayan consumido todas las APDU de la traza.
//   - probar*(): los vectores de la criptografía EV2 (AN12196 y los calculados con tarjeta/ev2.py).
#pragma once
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include <CanalApdu.h>
#include <Ev2.h>
#include <Tarjeta424.h>

#include "vectores.h"

namespace repro {

using namespace vectores424;

constexpr size_t MAX_TRAZA = 16;  // el escenario más largo tiene 9 APDU

// Tiempos del canal falso (opcionales): `reloj` devuelve microsegundos
struct Medidas {
  uint32_t (*reloj)() = nullptr;
  uint32_t entrada[MAX_TRAZA] = {0};  // al llamar a transmitir()
  uint32_t salida[MAX_TRAZA] = {0};   // al volver de transmitir()
  size_t n = 0;
};

inline void hex(char *destino, size_t cap, const uint8_t *d, size_t n) {
  size_t p = 0;
  for (size_t i = 0; i < n && p + 3 <= cap; i++) p += snprintf(destino + p, cap - p, "%02x", d[i]);
  if (p < cap) destino[p] = 0;
}

class CanalGrabado : public tt::CanalApdu {
 public:
  CanalGrabado(const Escenario &e, Medidas *medidas = nullptr) : e_(e), medidas_(medidas) { fallo_[0] = 0; }

  bool transmitir(const uint8_t *apdu, size_t lenApdu, uint8_t *resp, size_t &lenResp) override {
    const size_t i = usadas_;
    if (medidas_ && medidas_->reloj && i < MAX_TRAZA) medidas_->entrada[i] = medidas_->reloj();
    const bool r = responder(i, apdu, lenApdu, resp, lenResp);
    if (medidas_ && medidas_->reloj && i < MAX_TRAZA) {
      medidas_->salida[i] = medidas_->reloj();
      medidas_->n = i + 1;
    }
    return r;
  }

  size_t usadas() const { return usadas_; }
  bool hayFallo() const { return fallo_[0] != 0; }
  const char *fallo() const { return fallo_; }

 private:
  bool responder(size_t i, const uint8_t *apdu, size_t lenApdu, uint8_t *resp, size_t &lenResp) {
    usadas_++;
    if (i >= e_.nTraza) {
      anotar("APDU #%u de más: el controlador envió %u bytes y la traza ya terminó", unsigned(i), unsigned(lenApdu));
      lenResp = 0;
      return false;
    }
    const Intercambio &t = e_.traza[i];
    if (lenApdu != t.largoApdu || memcmp(apdu, t.apdu, lenApdu) != 0) {
      size_t j = 0;
      while (j < lenApdu && j < t.largoApdu && apdu[j] == t.apdu[j]) j++;
      char a[40], b[40];
      hex(a, sizeof(a), apdu + (j < lenApdu ? j : lenApdu), lenApdu - j < 8 ? lenApdu - j : 8);
      hex(b, sizeof(b), t.apdu + (j < t.largoApdu ? j : t.largoApdu), t.largoApdu - j < 8 ? t.largoApdu - j : 8);
      anotar("APDU #%u difiere en el byte %u (largo %u, esperado %u): obtenido %s esperado %s", unsigned(i),
             unsigned(j), unsigned(lenApdu), unsigned(t.largoApdu), a, b);
      lenResp = 0;
      return false;
    }
    if (!t.hayRespuesta) {
      lenResp = 0;
      return false;
    }
    if (t.largoRespuesta > lenResp) {
      anotar("APDU #%u: la respuesta grabada (%u B) no cabe en %u", unsigned(i), unsigned(t.largoRespuesta),
             unsigned(lenResp));
      lenResp = 0;
      return false;
    }
    memcpy(resp, t.respuesta, t.largoRespuesta);
    lenResp = t.largoRespuesta;
    return true;
  }

  void anotar(const char *formato, ...) __attribute__((format(printf, 2, 3))) {
    if (fallo_[0]) return;  // se queda el primero
    va_list v;
    va_start(v, formato);
    vsnprintf(fallo_, sizeof(fallo_), formato, v);
    va_end(v);
  }

  const Escenario &e_;
  Medidas *medidas_;
  size_t usadas_ = 0;
  char fallo_[200];
};

class AzarGrabado : public tt::FuenteAzar {
 public:
  explicit AzarGrabado(const Escenario &e) : e_(e) {}
  void rellenar(uint8_t *destino, size_t n) override {
    if (n != 16 || usados_ >= e_.nRndA) {
      sobran_ = true;  // el controlador pidió más azar (o de otro tamaño) del que grabó el Python
      memset(destino, 0, n);
      return;
    }
    memcpy(destino, e_.rndA + 16 * usados_, n);
    usados_++;
  }
  size_t usados() const { return usados_; }
  bool sobran() const { return sobran_; }

 private:
  const Escenario &e_;
  size_t usados_ = 0;
  bool sobran_ = false;
};

inline bool esOp(const Paso &p, const char *op) { return strcmp(p.op, op) == 0; }

inline const char *nombreError(tt::ErrorTarjeta e) {
  switch (e) {
    case tt::ErrorTarjeta::OK: return "OK";
    case tt::ErrorTarjeta::SIN_RESPUESTA: return "SIN_RESPUESTA";
    case tt::ErrorTarjeta::AUTENTICACION_RECHAZADA: return "AUTENTICACION_RECHAZADA";
    case tt::ErrorTarjeta::TARJETA_AJENA: return "TARJETA_AJENA";
    case tt::ErrorTarjeta::COMANDO_RECHAZADO: return "COMANDO_RECHAZADO";
    case tt::ErrorTarjeta::INTEGRIDAD: return "INTEGRIDAD";
    case tt::ErrorTarjeta::VERIFICACION: return "VERIFICACION";
    case tt::ErrorTarjeta::SIN_SESION: return "SIN_SESION";
    case tt::ErrorTarjeta::PARAMETRO: return "PARAMETRO";
    case tt::ErrorTarjeta::RESPUESTA_INVALIDA: return "RESPUESTA_INVALIDA";
  }
  return "?";
}

// Corre el escenario completo. true si todo coincide; si no, `msg` dice qué falló primero.
inline bool ejecutarEscenario(const Escenario &e, char *msg, size_t cap, Medidas *medidas = nullptr) {
  CanalGrabado canal(e, medidas);
  AzarGrabado azar(e);
  tt::Tarjeta424 tarjeta(canal, e.uid, e.k1, e.k2, azar);
  bool bien = true;
  for (size_t i = 0; i < e.nPasos && bien; i++) {
    const Paso &p = e.pasos[i];
    uint8_t area[tt::TAM_AREA_TARJETA];
    memset(area, 0xEE, sizeof(area));
    tt::ErrorTarjeta r;
    if (esOp(p, "autenticar")) r = tarjeta.autenticar();
    else if (esOp(p, "leer_area")) r = tarjeta.leerArea(area);
    else if (esOp(p, "escribir_cabecera")) r = tarjeta.escribirCabecera(p.datos, p.largoDatos);
    else if (esOp(p, "escribir_registro")) r = tarjeta.escribirRegistro(p.indice, p.datos, p.largoDatos);
    else if (esOp(p, "reiniciar_sesion")) r = tarjeta.reiniciarSesion();
    else {
      snprintf(msg, cap, "%s paso %u: operación desconocida '%s'", e.nombre, unsigned(i), p.op);
      return false;
    }
    const char *esperado = p.error ? p.error : "OK";
    if (strcmp(nombreError(r), esperado) != 0) {
      snprintf(msg, cap, "%s paso %u (%s): error %s, esperado %s%s%s", e.nombre, unsigned(i), p.op, nombreError(r),
               esperado, canal.hayFallo() ? "; canal: " : "", canal.hayFallo() ? canal.fallo() : "");
      bien = false;
    } else if (r == tt::ErrorTarjeta::COMANDO_RECHAZADO && tarjeta.ultimoSw() != p.sw) {
      snprintf(msg, cap, "%s paso %u (%s): SW %04x, esperado %04x", e.nombre, unsigned(i), p.op,
               unsigned(tarjeta.ultimoSw()), unsigned(p.sw));
      bien = false;
    } else if (r == tt::ErrorTarjeta::OK && esOp(p, "leer_area") &&
               (p.largoResultado != tt::TAM_AREA_TARJETA || memcmp(area, p.resultado, tt::TAM_AREA_TARJETA) != 0)) {
      snprintf(msg, cap, "%s paso %u (leer_area): el área leída no coincide con la grabada", e.nombre, unsigned(i));
      bien = false;
    } else if (canal.hayFallo()) {
      snprintf(msg, cap, "%s paso %u (%s): %s", e.nombre, unsigned(i), p.op, canal.fallo());
      bien = false;
    }
  }
  if (!bien) return false;
  if (canal.usadas() != e.nTraza) {
    snprintf(msg, cap, "%s: el controlador envió %u APDU y la traza tiene %u", e.nombre, unsigned(canal.usadas()),
             unsigned(e.nTraza));
    return false;
  }
  if (azar.usados() != e.nRndA || azar.sobran()) {
    snprintf(msg, cap, "%s: el controlador pidió %u RndA (la traza grabó %u)", e.nombre, unsigned(azar.usados()),
             unsigned(e.nRndA));
    return false;
  }
  return true;
}

// --- Criptografía EV2 ---

inline bool igual(const uint8_t *a, const uint8_t *b, size_t n) { return memcmp(a, b, n) == 0; }

inline bool probarAutenticacion(char *msg, size_t cap) {
  using namespace tt::ev2;
  for (size_t i = 0; i < N_EV2_AUTENTICACIONES; i++) {
    const Ev2Autenticacion &v = EV2_AUTENTICACIONES[i];
    uint8_t iv[16] = {0}, rndB[16], parte2[32], claro[32], rot[16], enc[16], mac[16];
    aesCbcDescifrar(v.k, iv, v.eRndB, 16, rndB);
    if (!igual(rndB, v.rndB, 16)) { snprintf(msg, cap, "%s: RndB descifrado", v.fuente); return false; }
    memcpy(parte2, v.rndA, 16);
    rotarIzquierda(v.rndB, parte2 + 16);
    aesCbcCifrar(v.k, iv, parte2, 32, parte2);
    if (!igual(parte2, v.parte2, 32)) { snprintf(msg, cap, "%s: parte 2", v.fuente); return false; }
    aesCbcDescifrar(v.k, iv, v.respuesta, 32, claro);
    rotarDerecha(claro + 4, rot);
    if (!igual(claro, v.ti, 4) || !igual(rot, v.rndA, 16)) {
      snprintf(msg, cap, "%s: TI o RndA' de la respuesta", v.fuente);
      return false;
    }
    clavesSesion(v.k, v.rndA, v.rndB, enc, mac);
    if (!igual(enc, v.sesEnc, 16)) { snprintf(msg, cap, "%s: SesAuthENCKey", v.fuente); return false; }
    if (!igual(mac, v.sesMac, 16)) { snprintf(msg, cap, "%s: SesAuthMACKey", v.fuente); return false; }
  }
  return N_EV2_AUTENTICACIONES > 0;
}

inline bool probarComandos(char *msg, size_t cap) {
  using namespace tt::ev2;
  for (size_t i = 0; i < N_EV2_COMANDOS; i++) {
    const Ev2Comando &v = EV2_COMANDOS[i];
    Sesion s;
    s.iniciar(v.claveEnc, v.claveMac, v.ti, v.cmdCtr);
    uint8_t cif[64], mac[8];
    const size_t n = s.cifrarComando(v.datosClaro, v.largoDatosClaro, cif);
    if (n != v.largoDatosCifrados || !igual(cif, v.datosCifrados, n)) {
      snprintf(msg, cap, "%s: datos cifrados", v.fuente);
      return false;
    }
    if (!s.macComando(v.ins, v.cabecera, v.largoCabecera, v.datosCifrados, v.largoDatosCifrados, mac) ||
        !igual(mac, v.macComando, 8)) {
      snprintf(msg, cap, "%s: MAC del comando", v.fuente);
      return false;
    }
    size_t claro;
    if (!s.descifrarComando(cif, n, claro) || claro != v.largoDatosClaro || !igual(cif, v.datosClaro, claro)) {
      snprintf(msg, cap, "%s: descifrado del comando", v.fuente);
      return false;
    }
  }
  return N_EV2_COMANDOS > 0;
}

inline bool probarRespuestas(char *msg, size_t cap) {
  using namespace tt::ev2;
  for (size_t i = 0; i < N_EV2_RESPUESTAS; i++) {
    const Ev2Respuesta &v = EV2_RESPUESTAS[i];
    Sesion s;
    s.iniciar(v.claveEnc, v.claveMac, v.ti, v.cmdCtr);  // el CmdCtr del vector ya es el de la respuesta
    uint8_t mac[8];
    if (!s.macRespuesta(v.codigo, v.datosCifrados, v.largoDatosCifrados, mac) || !igual(mac, v.mac, 8)) {
      snprintf(msg, cap, "%s: MAC de la respuesta", v.fuente);
      return false;
    }
    if (v.largoDatosCifrados) {
      uint8_t cif[96];
      const size_t n = s.cifrarRespuesta(v.datosClaro, v.largoDatosClaro, cif);
      if (n != v.largoDatosCifrados || !igual(cif, v.datosCifrados, n)) {
        snprintf(msg, cap, "%s: datos cifrados de la respuesta", v.fuente);
        return false;
      }
      size_t claro;
      if (!s.descifrarRespuesta(cif, n, claro) || claro != v.largoDatosClaro || !igual(cif, v.datosClaro, claro)) {
        snprintf(msg, cap, "%s: descifrado de la respuesta", v.fuente);
        return false;
      }
    }
  }
  return N_EV2_RESPUESTAS > 0;
}

inline bool probarRelleno(char *msg, size_t cap) {
  using namespace tt::ev2;
  for (size_t i = 0; i < N_EV2_RELLENOS; i++) {
    const Ev2Relleno &v = EV2_RELLENOS[i];
    uint8_t r[48];
    const size_t n = rellenar(v.claro, v.largoClaro, r);
    if (n != v.largoRelleno || !igual(r, v.relleno, n)) { snprintf(msg, cap, "relleno #%u", unsigned(i)); return false; }
    size_t claro;
    if (!quitarRelleno(v.relleno, v.largoRelleno, claro) || claro != v.largoClaro) {
      snprintf(msg, cap, "quitar relleno #%u", unsigned(i));
      return false;
    }
  }
  // Rellenos inválidos: vacío, longitud no múltiplo de 16, sin 80h, 80h a 16 o más bytes del final
  size_t claro;
  const uint8_t sin80[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
  const uint8_t ceros[16] = {0};
  uint8_t lejos[32] = {0};
  lejos[0] = 0x80;
  const uint8_t bueno[16] = {0x80};
  if (quitarRelleno(sin80, 0, claro)) { snprintf(msg, cap, "relleno vacío aceptado"); return false; }
  if (quitarRelleno(sin80, 15, claro)) { snprintf(msg, cap, "relleno de 15 B aceptado"); return false; }
  if (quitarRelleno(sin80, 16, claro)) { snprintf(msg, cap, "relleno sin 80h aceptado"); return false; }
  if (quitarRelleno(ceros, 16, claro)) { snprintf(msg, cap, "relleno de ceros aceptado"); return false; }
  if (quitarRelleno(lejos, 32, claro)) { snprintf(msg, cap, "80h a 31 ceros del final aceptado"); return false; }
  if (!quitarRelleno(bueno, 16, claro) || claro != 0) { snprintf(msg, cap, "bloque 80 00.. rechazado"); return false; }
  return N_EV2_RELLENOS > 0;
}

inline bool probarTruncado(char *msg, size_t cap) {
  for (size_t i = 0; i < N_EV2_TRUNCADOS; i++) {
    uint8_t mac[8];
    tt::ev2::truncarMac(EV2_TRUNCADOS[i].cmac, mac);
    if (!igual(mac, EV2_TRUNCADOS[i].mac, 8)) { snprintf(msg, cap, "truncado #%u", unsigned(i)); return false; }
  }
  // macIgual: distingue un solo bit y no mira más allá de `largo`
  const uint8_t a[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  uint8_t b[8];
  memcpy(b, a, 8);
  if (!tt::ev2::macIgual(a, b, 8)) { snprintf(msg, cap, "macIgual rechaza iguales"); return false; }
  b[7] ^= 0x01;
  if (tt::ev2::macIgual(a, b, 8)) { snprintf(msg, cap, "macIgual acepta distintos"); return false; }
  return N_EV2_TRUNCADOS > 0;
}

}  // namespace repro
