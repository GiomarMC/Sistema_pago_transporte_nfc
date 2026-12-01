#include "Tarjeta424.h"

#include <mbedtls/platform_util.h>
#include <string.h>

namespace tt {

namespace {

// apdu424.py
constexpr uint8_t CLA_NATIVO = 0x90;
constexpr uint8_t INS_AUTH_EV2_FIRST = 0x71;
constexpr uint8_t INS_FRAME_ADICIONAL = 0xAF;
constexpr uint8_t INS_READ_DATA = 0xAD;
constexpr uint8_t INS_WRITE_DATA = 0x8D;
constexpr uint8_t OPERATION_OK = 0x00;
constexpr uint16_t SW_OK = 0x9100;
constexpr uint16_t SW_SIGUE = 0x91AF;
constexpr uint16_t SW_ISO_OK = 0x9000;
// ISOSelectFile del DF de la aplicación NDEF: 00 A4 04 00 07 D2760000850101 00
constexpr uint8_t SELECT_DF[] = {0x00, 0xA4, 0x04, 0x00, 0x07, 0xD2, 0x76, 0x00, 0x00, 0x85, 0x01, 0x01, 0x00};

// ntag424.py
constexpr uint8_t ARCHIVO_AREA = 3;
constexpr uint8_t CLAVE_LECTURA = 1, CLAVE_ESCRITURA = 2;
constexpr size_t TAM_CABECERA_DATOS = 7;  // archivo(1) || offset(3 LE) || longitud(3 LE)

const uint8_t IV_CERO[ev2::TAM_BLOQUE] = {0};

// Cabecera de 90 INS 00 00 [Lc datos] 00: devuelve cuántos bytes ocupa (con Lc si hay cuerpo). El llamador escribe
// el cuerpo detrás y cierra con Le = 00.
size_t cabeceraApdu(uint8_t *apdu, uint8_t ins, size_t lenCuerpo) {
  apdu[0] = CLA_NATIVO;
  apdu[1] = ins;
  apdu[2] = 0x00;
  apdu[3] = 0x00;
  if (lenCuerpo == 0) return 4;
  apdu[4] = uint8_t(lenCuerpo);
  return 5;
}

void cabeceraDatos(uint8_t *c, uint8_t archivo, uint32_t offset, uint32_t longitud) {
  c[0] = archivo;
  c[1] = uint8_t(offset);
  c[2] = uint8_t(offset >> 8);
  c[3] = uint8_t(offset >> 16);
  c[4] = uint8_t(longitud);
  c[5] = uint8_t(longitud >> 8);
  c[6] = uint8_t(longitud >> 16);
}

}  // namespace

// --- Ntag424 ----------------------------------------------------------------------------------------------

void Ntag424::olvidarSesion() {
  sesion_.borrar();
  haySesion_ = false;
  claveSesion_ = 0;
}

ErrorTarjeta Ntag424::fallar(ErrorTarjeta e) {
  olvidarSesion();
  return e;
}

ErrorTarjeta Ntag424::enviar(const uint8_t *apdu, size_t lenApdu, uint8_t *resp, size_t &lenDatos, uint16_t &sw) {
  size_t n = MAX_RESPUESTA_424;
  if (!canal_.transmitir(apdu, lenApdu, resp, n)) return fallar(ErrorTarjeta::SIN_RESPUESTA);
  if (n < 2 || n > MAX_RESPUESTA_424) return fallar(ErrorTarjeta::RESPUESTA_INVALIDA);
  sw = uint16_t((resp[n - 2] << 8) | resp[n - 1]);
  lenDatos = n - 2;
  return ErrorTarjeta::OK;
}

ErrorTarjeta Ntag424::seleccionar() {
  olvidarSesion();
  ultimoSw_ = 0;
  uint8_t resp[MAX_RESPUESTA_424];
  size_t n;
  uint16_t sw;
  const ErrorTarjeta e = enviar(SELECT_DF, sizeof(SELECT_DF), resp, n, sw);
  if (e != ErrorTarjeta::OK) return e;
  if (sw != SW_ISO_OK) {
    ultimoSw_ = sw;
    return ErrorTarjeta::COMANDO_RECHAZADO;
  }
  return ErrorTarjeta::OK;
}

ErrorTarjeta Ntag424::autenticar(uint8_t numero, const uint8_t clave[ev2::TAM_CLAVE]) {
  olvidarSesion();
  ultimoSw_ = 0;
  uint8_t apdu[5 + 2 * ev2::TAM_BLOQUE + 1];
  uint8_t resp[MAX_RESPUESTA_424];
  size_t n;
  uint16_t sw;

  // Parte 1: 90 71 00 00 02 <numero> 00 00 -> 91 AF + E(K, RndB)
  size_t i = cabeceraApdu(apdu, INS_AUTH_EV2_FIRST, 2);
  apdu[i++] = numero;
  apdu[i++] = 0x00;
  apdu[i++] = 0x00;
  ErrorTarjeta e = enviar(apdu, i, resp, n, sw);
  if (e != ErrorTarjeta::OK) return e;
  if (sw != SW_SIGUE || n != ev2::TAM_BLOQUE) return fallar(ErrorTarjeta::AUTENTICACION_RECHAZADA);

  uint8_t rndB[ev2::TAM_BLOQUE], rndA[ev2::TAM_BLOQUE], claro[2 * ev2::TAM_BLOQUE];
  ev2::aesCbcDescifrar(clave, IV_CERO, resp, ev2::TAM_BLOQUE, rndB);
  azar_.rellenar(rndA, sizeof(rndA));  // RndA se elige DESPUÉS de recibir RndB (como el Python)

  // Parte 2: E(K, RndA || rotl1(RndB)) -> 91 00 + E(K, TI || RndA' || PDcap2 || PCDcap2)
  uint8_t parte2[2 * ev2::TAM_BLOQUE];
  memcpy(parte2, rndA, ev2::TAM_BLOQUE);
  ev2::rotarIzquierda(rndB, parte2 + ev2::TAM_BLOQUE);
  ev2::aesCbcCifrar(clave, IV_CERO, parte2, sizeof(parte2), parte2);
  i = cabeceraApdu(apdu, INS_FRAME_ADICIONAL, sizeof(parte2));
  memcpy(apdu + i, parte2, sizeof(parte2));
  i += sizeof(parte2);
  apdu[i++] = 0x00;
  e = enviar(apdu, i, resp, n, sw);
  if (e == ErrorTarjeta::OK && (sw != SW_OK || n != 2 * ev2::TAM_BLOQUE)) e = fallar(ErrorTarjeta::AUTENTICACION_RECHAZADA);
  if (e == ErrorTarjeta::OK) {
    ev2::aesCbcDescifrar(clave, IV_CERO, resp, sizeof(claro), claro);
    // claro = TI(4) || RndA'(16) || PDcap2(6) || PCDcap2(6); rotr1(RndA') debe ser RndA
    uint8_t rotado[ev2::TAM_BLOQUE];
    ev2::rotarDerecha(claro + 4, rotado);
    if (!ev2::macIgual(rotado, rndA, ev2::TAM_BLOQUE)) {
      e = fallar(ErrorTarjeta::TARJETA_AJENA);
    } else {
      uint8_t enc[ev2::TAM_CLAVE], mac[ev2::TAM_CLAVE];
      ev2::clavesSesion(clave, rndA, rndB, enc, mac);
      sesion_.iniciar(enc, mac, claro, 0);
      haySesion_ = true;
      claveSesion_ = numero;
      mbedtls_platform_zeroize(enc, sizeof(enc));
      mbedtls_platform_zeroize(mac, sizeof(mac));
    }
    mbedtls_platform_zeroize(rotado, sizeof(rotado));
  }
  mbedtls_platform_zeroize(rndA, sizeof(rndA));
  mbedtls_platform_zeroize(rndB, sizeof(rndB));
  mbedtls_platform_zeroize(claro, sizeof(claro));
  mbedtls_platform_zeroize(parte2, sizeof(parte2));
  return e;
}

ErrorTarjeta Ntag424::comando(uint8_t ins, const uint8_t *cabecera, size_t lenCabecera, const uint8_t *datos,
                              size_t lenDatos, Modo modo, uint8_t *resp, size_t &lenResp) {
  ultimoSw_ = 0;
  const size_t capacidad = lenResp;
  lenResp = 0;
  if (modo != Modo::PLAIN && !haySesion_) return ErrorTarjeta::SIN_SESION;
  if (haySesion_ && sesion_.agotada()) return fallar(ErrorTarjeta::SIN_SESION);  // CmdCtr = FFFFh: hay que reautenticar

  // Cuerpo = cabecera || datos (cifrados en FULL) || MAC (en MAC y FULL); cabe en una APDU de 80 B (5 + cuerpo + Le)
  const size_t lenCifrado = (modo == Modo::FULL && lenDatos) ? (lenDatos / ev2::TAM_BLOQUE + 1) * ev2::TAM_BLOQUE
                                                              : lenDatos;
  const size_t lenCuerpo = lenCabecera + lenCifrado + (modo == Modo::PLAIN ? 0 : ev2::TAM_MAC);
  if (5 + lenCuerpo + 1 > MAX_APDU_424) return ErrorTarjeta::PARAMETRO;

  uint8_t apdu[MAX_APDU_424];
  size_t i = cabeceraApdu(apdu, ins, lenCuerpo);
  uint8_t *cuerpo = apdu + i;
  if (lenCabecera) memcpy(cuerpo, cabecera, lenCabecera);
  uint8_t *datosEnviados = cuerpo + lenCabecera;
  if (modo == Modo::FULL && lenDatos) sesion_.cifrarComando(datos, lenDatos, datosEnviados);
  else if (lenDatos) memcpy(datosEnviados, datos, lenDatos);
  i += lenCabecera + lenCifrado;
  if (modo != Modo::PLAIN) {
    sesion_.macComando(ins, cabecera, lenCabecera, datosEnviados, lenCifrado, apdu + i);
    i += ev2::TAM_MAC;
  }
  apdu[i++] = 0x00;

  uint8_t r[MAX_RESPUESTA_424];
  size_t n;
  uint16_t sw;
  const ErrorTarjeta e = enviar(apdu, i, r, n, sw);
  if (e != ErrorTarjeta::OK) return e;
  if (sw != SW_OK) {
    ultimoSw_ = sw;
    return fallar(ErrorTarjeta::COMANDO_RECHAZADO);
  }

  if (haySesion_) {
    sesion_.avanzar();  // la respuesta se firma con el CmdCtr ya incrementado (DS §9.1.2)
    if (modo != Modo::PLAIN) {
      if (n < ev2::TAM_MAC) return fallar(ErrorTarjeta::INTEGRIDAD);
      n -= ev2::TAM_MAC;
      uint8_t esperado[ev2::TAM_MAC];
      if (!sesion_.macRespuesta(OPERATION_OK, r, n, esperado) || !ev2::macIgual(r + n, esperado, ev2::TAM_MAC))
        return fallar(ErrorTarjeta::INTEGRIDAD);
      if (modo == Modo::FULL && n) {
        size_t claro;
        if (!sesion_.descifrarRespuesta(r, n, claro)) return fallar(ErrorTarjeta::INTEGRIDAD);
        n = claro;
      }
    }
  }
  if (resp == nullptr) return ErrorTarjeta::OK;  // el llamador no quiere los datos
  if (n > capacidad) return ErrorTarjeta::RESPUESTA_INVALIDA;
  if (n) memcpy(resp, r, n);
  lenResp = n;
  return ErrorTarjeta::OK;
}

ErrorTarjeta Ntag424::leerDatos(uint8_t archivo, uint32_t offset, uint32_t longitud, Modo modo, uint8_t *salida) {
  uint8_t cab[TAM_CABECERA_DATOS];
  cabeceraDatos(cab, archivo, offset, longitud);
  size_t n = longitud;  // más datos de los pedidos no caben: RESPUESTA_INVALIDA, sin cerrar la sesión (como el Python)
  const ErrorTarjeta e = comando(INS_READ_DATA, cab, sizeof(cab), nullptr, 0, modo, salida, n);
  if (e != ErrorTarjeta::OK) return e;
  return n == longitud ? ErrorTarjeta::OK : ErrorTarjeta::RESPUESTA_INVALIDA;
}

ErrorTarjeta Ntag424::escribirDatos(uint8_t archivo, uint32_t offset, const uint8_t *datos, size_t len,
                                    Modo modo) {
  uint8_t cab[TAM_CABECERA_DATOS];
  cabeceraDatos(cab, archivo, offset, uint32_t(len));
  size_t n = 0;
  return comando(INS_WRITE_DATA, cab, sizeof(cab), datos, len, modo, nullptr, n);  // los datos de respuesta se ignoran
}

// --- Tarjeta424 -------------------------------------------------------------------------------------------

Tarjeta424::Tarjeta424(CanalApdu &canal, const uint8_t uid[7], const uint8_t k1[ev2::TAM_CLAVE],
                       const uint8_t k2[ev2::TAM_CLAVE], FuenteAzar &azar)
    : chip_(canal, azar) {
  memcpy(uid_, uid, sizeof(uid_));
  memcpy(k1_, k1, sizeof(k1_));
  memcpy(k2_, k2, sizeof(k2_));
}

Tarjeta424::~Tarjeta424() {
  mbedtls_platform_zeroize(k1_, sizeof(k1_));
  mbedtls_platform_zeroize(k2_, sizeof(k2_));
}

ErrorTarjeta Tarjeta424::autenticar() {
  const ErrorTarjeta e = chip_.seleccionar();
  if (e != ErrorTarjeta::OK) return e;
  return chip_.autenticar(CLAVE_LECTURA, k1_);
}

ErrorTarjeta Tarjeta424::leerArea(uint8_t salida[TAM_AREA_TARJETA]) {
  return chip_.leerDatos(ARCHIVO_AREA, 0, TAM_AREA_TARJETA, Ntag424::Modo::FULL, salida);
}

ErrorTarjeta Tarjeta424::paraEscribir() {
  if (chip_.claveSesion() == CLAVE_ESCRITURA) return ErrorTarjeta::OK;
  if (chip_.claveSesion() < 0) return ErrorTarjeta::SIN_SESION;
  return chip_.autenticar(CLAVE_ESCRITURA, k2_);  // sin ISOSelect: se cambia de clave dentro de la aplicación
}

ErrorTarjeta Tarjeta424::escribirCabecera(const uint8_t *datos, size_t len) {
  if (len != TAM_CABECERA_TARJETA) return ErrorTarjeta::PARAMETRO;
  const ErrorTarjeta e = paraEscribir();
  if (e != ErrorTarjeta::OK) return e;
  return chip_.escribirDatos(ARCHIVO_AREA, 0, datos, len, Ntag424::Modo::FULL);
}

ErrorTarjeta Tarjeta424::escribirRegistro(int indice, const uint8_t *datos, size_t len) {
  if (indice != 0 && indice != 1) return ErrorTarjeta::PARAMETRO;
  if (len != TAM_REGISTRO_TARJETA) return ErrorTarjeta::PARAMETRO;
  ErrorTarjeta e = paraEscribir();
  if (e != ErrorTarjeta::OK) return e;
  const uint32_t offset = uint32_t(OFFSET_REGISTRO_TARJETA[indice]);
  e = chip_.escribirDatos(ARCHIVO_AREA, offset, datos, len, Ntag424::Modo::FULL);
  if (e != ErrorTarjeta::OK) return e;
  uint8_t leido[TAM_REGISTRO_TARJETA];
  e = chip_.leerDatos(ARCHIVO_AREA, offset, TAM_REGISTRO_TARJETA, Ntag424::Modo::FULL, leido);
  if (e != ErrorTarjeta::OK) return e;
  return memcmp(leido, datos, len) == 0 ? ErrorTarjeta::OK : ErrorTarjeta::VERIFICACION;
}

bool Tarjeta424::contador(uint32_t &valor) {
  (void)valor;
  return false;  // SDMReadCtr no sirve de contador de validadores y nadie puede leerlo (SDMCtrRet = F)
}

ErrorTarjeta Tarjeta424::reiniciarSesion() { return chip_.seleccionar(); }

}  // namespace tt
