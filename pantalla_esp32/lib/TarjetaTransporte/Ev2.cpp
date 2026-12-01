#include "Ev2.h"

#include <mbedtls/aes.h>
#include <mbedtls/platform_util.h>
#include <string.h>

#include "Claves424.h"

namespace tt {
namespace ev2 {

namespace {

constexpr uint8_t ETIQUETA_SV_ENC[6] = {0xA5, 0x5A, 0x00, 0x01, 0x00, 0x80};
constexpr uint8_t ETIQUETA_SV_MAC[6] = {0x5A, 0xA5, 0x00, 0x01, 0x00, 0x80};
constexpr uint8_t ETIQUETA_IV_COMANDO[2] = {0xA5, 0x5A};
constexpr uint8_t ETIQUETA_IV_RESPUESTA[2] = {0x5A, 0xA5};

bool cbc(int modo, const uint8_t clave[TAM_CLAVE], const uint8_t iv[TAM_BLOQUE], const uint8_t *entrada,
         size_t largo, uint8_t *salida) {
  if (largo % TAM_BLOQUE) return false;
  uint8_t copiaIv[TAM_BLOQUE];  // mbedtls actualiza el IV en cada bloque
  memcpy(copiaIv, iv, TAM_BLOQUE);
  mbedtls_aes_context aes;
  mbedtls_aes_init(&aes);
  if (modo == MBEDTLS_AES_ENCRYPT) mbedtls_aes_setkey_enc(&aes, clave, 128);
  else mbedtls_aes_setkey_dec(&aes, clave, 128);
  const int r = mbedtls_aes_crypt_cbc(&aes, modo, largo, copiaIv, entrada, salida);
  mbedtls_aes_free(&aes);
  return r == 0;
}

void ivDe(const Sesion &s, const uint8_t etiqueta[2], uint8_t iv[TAM_BLOQUE]) {
  uint8_t bloque[TAM_BLOQUE] = {0};
  memcpy(bloque, etiqueta, 2);
  memcpy(bloque + 2, s.ti, TAM_TI);
  bloque[6] = uint8_t(s.cmdCtr & 0xFF);  // CmdCtr, LSB primero
  bloque[7] = uint8_t(s.cmdCtr >> 8);
  aesEcb(s.claveEnc, bloque, iv);
}

size_t cifrarCon(const Sesion &s, const uint8_t etiqueta[2], const uint8_t *datos, size_t largo, uint8_t *salida) {
  uint8_t iv[TAM_BLOQUE];
  ivDe(s, etiqueta, iv);
  const size_t n = rellenar(datos, largo, salida);
  cbc(MBEDTLS_AES_ENCRYPT, s.claveEnc, iv, salida, n, salida);
  mbedtls_platform_zeroize(iv, sizeof(iv));
  return n;
}

bool descifrarCon(const Sesion &s, const uint8_t etiqueta[2], uint8_t *datos, size_t largo, size_t &largoClaro) {
  if (largo == 0 || largo % TAM_BLOQUE) return false;
  uint8_t iv[TAM_BLOQUE];
  ivDe(s, etiqueta, iv);
  const bool ok = cbc(MBEDTLS_AES_DECRYPT, s.claveEnc, iv, datos, largo, datos);
  mbedtls_platform_zeroize(iv, sizeof(iv));
  return ok && quitarRelleno(datos, largo, largoClaro);
}

}  // namespace

void aesEcb(const uint8_t clave[TAM_CLAVE], const uint8_t entrada[TAM_BLOQUE], uint8_t salida[TAM_BLOQUE]) {
  mbedtls_aes_context aes;
  mbedtls_aes_init(&aes);
  mbedtls_aes_setkey_enc(&aes, clave, 128);
  mbedtls_aes_crypt_ecb(&aes, MBEDTLS_AES_ENCRYPT, entrada, salida);
  mbedtls_aes_free(&aes);
}

bool aesCbcCifrar(const uint8_t clave[TAM_CLAVE], const uint8_t iv[TAM_BLOQUE], const uint8_t *entrada, size_t largo,
                  uint8_t *salida) {
  return cbc(MBEDTLS_AES_ENCRYPT, clave, iv, entrada, largo, salida);
}

bool aesCbcDescifrar(const uint8_t clave[TAM_CLAVE], const uint8_t iv[TAM_BLOQUE], const uint8_t *entrada,
                     size_t largo, uint8_t *salida) {
  return cbc(MBEDTLS_AES_DECRYPT, clave, iv, entrada, largo, salida);
}

void truncarMac(const uint8_t cmac[TAM_BLOQUE], uint8_t mac[TAM_MAC]) {
  for (size_t i = 0; i < TAM_MAC; i++) mac[i] = cmac[2 * i + 1];
}

void macTruncado(const uint8_t clave[TAM_CLAVE], const uint8_t *datos, size_t largo, uint8_t mac[TAM_MAC]) {
  uint8_t completo[TAM_BLOQUE];
  cmacAes128(clave, datos, largo, completo);
  truncarMac(completo, mac);
}

bool macIgual(const uint8_t *a, const uint8_t *b, size_t largo) {
  uint8_t diferencia = 0;
  for (size_t i = 0; i < largo; i++) diferencia |= a[i] ^ b[i];
  return diferencia == 0;
}

size_t rellenar(const uint8_t *datos, size_t largo, uint8_t *salida) {
  const size_t total = largo + (TAM_BLOQUE - largo % TAM_BLOQUE);
  if (largo) memmove(salida, datos, largo);  // permite rellenar en el sitio
  salida[largo] = 0x80;
  memset(salida + largo + 1, 0, total - largo - 1);
  return total;
}

bool quitarRelleno(const uint8_t *datos, size_t largo, size_t &largoClaro) {
  if (largo == 0 || largo % TAM_BLOQUE) return false;
  size_t fin = largo;  // se descartan los ceros finales: el 80h debe estar a menos de 16 B del final
  while (fin > 0 && datos[fin - 1] == 0x00) fin--;
  if (fin == 0 || datos[fin - 1] != 0x80 || largo - fin >= TAM_BLOQUE) return false;
  largoClaro = fin - 1;
  return true;
}

void rotarIzquierda(const uint8_t entrada[TAM_BLOQUE], uint8_t salida[TAM_BLOQUE]) {
  uint8_t t[TAM_BLOQUE];
  memcpy(t, entrada + 1, TAM_BLOQUE - 1);
  t[TAM_BLOQUE - 1] = entrada[0];
  memcpy(salida, t, TAM_BLOQUE);
}

void rotarDerecha(const uint8_t entrada[TAM_BLOQUE], uint8_t salida[TAM_BLOQUE]) {
  uint8_t t[TAM_BLOQUE];
  memcpy(t + 1, entrada, TAM_BLOQUE - 1);
  t[0] = entrada[TAM_BLOQUE - 1];
  memcpy(salida, t, TAM_BLOQUE);
}

void clavesSesion(const uint8_t clave[TAM_CLAVE], const uint8_t rndA[TAM_BLOQUE], const uint8_t rndB[TAM_BLOQUE],
                  uint8_t claveEnc[TAM_CLAVE], uint8_t claveMac[TAM_CLAVE]) {
  // contexto = RndA[0:2] || (RndA[2:8] xor RndB[0:6]) || RndB[6:16] || RndA[8:16]; tras la etiqueta de 6 bytes
  uint8_t entrada[6 + 26];  // etiqueta(6) || contexto(2 + 6 + 10 + 8)
  uint8_t *contexto = entrada + 6;
  memcpy(contexto, rndA, 2);
  for (size_t i = 0; i < 6; i++) contexto[2 + i] = rndA[2 + i] ^ rndB[i];
  memcpy(contexto + 8, rndB + 6, 10);
  memcpy(contexto + 18, rndA + 8, 8);
  memcpy(entrada, ETIQUETA_SV_ENC, 6);
  cmacAes128(clave, entrada, sizeof(entrada), claveEnc);
  memcpy(entrada, ETIQUETA_SV_MAC, 6);
  cmacAes128(clave, entrada, sizeof(entrada), claveMac);
  mbedtls_platform_zeroize(entrada, sizeof(entrada));
}

void Sesion::iniciar(const uint8_t enc[TAM_CLAVE], const uint8_t mac[TAM_CLAVE], const uint8_t tiTarjeta[TAM_TI],
                     uint16_t ctr) {
  memcpy(claveEnc, enc, TAM_CLAVE);
  memcpy(claveMac, mac, TAM_CLAVE);
  memcpy(ti, tiTarjeta, TAM_TI);
  cmdCtr = ctr;
}

void Sesion::borrar() { mbedtls_platform_zeroize(this, sizeof(*this)); }

bool Sesion::avanzar() {
  if (agotada()) return false;
  cmdCtr++;
  return true;
}

void Sesion::ivComando(uint8_t iv[TAM_BLOQUE]) const { ivDe(*this, ETIQUETA_IV_COMANDO, iv); }
void Sesion::ivRespuesta(uint8_t iv[TAM_BLOQUE]) const { ivDe(*this, ETIQUETA_IV_RESPUESTA, iv); }

namespace {

bool macCon(const Sesion &s, uint8_t primero, const uint8_t *cabecera, size_t lenCabecera, const uint8_t *datos,
            size_t lenDatos, uint8_t mac[TAM_MAC]) {
  const size_t total = 1 + 2 + TAM_TI + lenCabecera + lenDatos;
  if (total > MAX_ENTRADA_MAC) return false;
  uint8_t entrada[MAX_ENTRADA_MAC];
  size_t n = 0;
  entrada[n++] = primero;
  entrada[n++] = uint8_t(s.cmdCtr & 0xFF);
  entrada[n++] = uint8_t(s.cmdCtr >> 8);
  memcpy(entrada + n, s.ti, TAM_TI);
  n += TAM_TI;
  if (lenCabecera) memcpy(entrada + n, cabecera, lenCabecera);
  n += lenCabecera;
  if (lenDatos) memcpy(entrada + n, datos, lenDatos);
  n += lenDatos;
  macTruncado(s.claveMac, entrada, n, mac);
  return true;
}

}  // namespace

bool Sesion::macComando(uint8_t ins, const uint8_t *cabecera, size_t lenCabecera, const uint8_t *datos,
                        size_t lenDatos, uint8_t mac[TAM_MAC]) const {
  return macCon(*this, ins, cabecera, lenCabecera, datos, lenDatos, mac);
}

bool Sesion::macRespuesta(uint8_t codigo, const uint8_t *datos, size_t lenDatos, uint8_t mac[TAM_MAC]) const {
  return macCon(*this, codigo, nullptr, 0, datos, lenDatos, mac);
}

size_t Sesion::cifrarComando(const uint8_t *datos, size_t largo, uint8_t *salida) const {
  return cifrarCon(*this, ETIQUETA_IV_COMANDO, datos, largo, salida);
}

size_t Sesion::cifrarRespuesta(const uint8_t *datos, size_t largo, uint8_t *salida) const {
  return cifrarCon(*this, ETIQUETA_IV_RESPUESTA, datos, largo, salida);
}

bool Sesion::descifrarComando(uint8_t *datos, size_t largo, size_t &largoClaro) const {
  return descifrarCon(*this, ETIQUETA_IV_COMANDO, datos, largo, largoClaro);
}

bool Sesion::descifrarRespuesta(uint8_t *datos, size_t largo, size_t &largoClaro) const {
  return descifrarCon(*this, ETIQUETA_IV_RESPUESTA, datos, largo, largoClaro);
}

}  // namespace ev2
}  // namespace tt
