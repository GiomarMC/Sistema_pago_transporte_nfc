// Mensajería segura EV2 de la NTAG 424 DNA: primitivas AES y sesión (M1-07, #41).
// Traducción exacta de transporte/tarjeta/ev2.py (M1-03/M1-04): lo que el firmware calcule debe coincidir bit a bit
// con el simulador y el controlador de Python, o la tarjeta responderá 91 1E (error de integridad).
// DS = hoja de datos NT4H2421Gx Rev. 3.0:
//   - claves de sesión: DS §9.1.7, p. 26      - CmdCtr y TI: DS §9.1.1-§9.1.2, p. 23
//   - MAC truncado: DS §9.1.3, p. 23          - IV y relleno del cifrado: DS §9.1.4, p. 24
//   - MAC y Full: DS §9.1.9-§9.1.10, pp. 27-28
//
// Funciones puras sobre mbedtls (sin Arduino, sin memoria dinámica): compilan también en el ordenador
// (test_host/test_tarjeta424.cpp). No incluye ChangeKey (el validador no cambia claves).
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace tt {
namespace ev2 {

constexpr size_t TAM_BLOQUE = 16;
constexpr size_t TAM_CLAVE = 16;
constexpr size_t TAM_TI = 4;
constexpr size_t TAM_MAC = 8;
constexpr uint16_t CMDCTR_MAXIMO = 0xFFFF;
// Lo más largo que se firma: INS(1) || CmdCtr(2) || TI(4) || cabecera || datos. El validador manda a lo sumo
// 7 B de cabecera y una APDU de 80 B (el cuerpo de una respuesta, 95 B menos SW y MAC, da 7 + 85); 96 basta y
// acota la pila.
constexpr size_t MAX_ENTRADA_MAC = 96;

// --- Primitivas AES (mbedtls modifica el IV al encadenar: aquí se trabaja sobre una copia) ---

void aesEcb(const uint8_t clave[TAM_CLAVE], const uint8_t entrada[TAM_BLOQUE], uint8_t salida[TAM_BLOQUE]);
// `largo` debe ser múltiplo de 16 (false si no); `entrada` y `salida` pueden ser el mismo búfer.
bool aesCbcCifrar(const uint8_t clave[TAM_CLAVE], const uint8_t iv[TAM_BLOQUE], const uint8_t *entrada, size_t largo,
                  uint8_t *salida);
bool aesCbcDescifrar(const uint8_t clave[TAM_CLAVE], const uint8_t iv[TAM_BLOQUE], const uint8_t *entrada,
                     size_t largo, uint8_t *salida);

// Los 8 bytes de índice impar (1, 3, ..., 15) del CMAC de 16 (DS §9.1.3)
void truncarMac(const uint8_t cmac[TAM_BLOQUE], uint8_t mac[TAM_MAC]);
// Truncado de AES-CMAC(clave, datos)
void macTruncado(const uint8_t clave[TAM_CLAVE], const uint8_t *datos, size_t largo, uint8_t mac[TAM_MAC]);
// Comparación en tiempo constante (el controlador verifica el MAC de las respuestas)
bool macIgual(const uint8_t *a, const uint8_t *b, size_t largo);

// ISO/IEC 9797-1 método 2: siempre 80h y ceros hasta múltiplo de 16 (16 B de datos dan 32). `salida` necesita
// espacio para largo + 16 B; devuelve la longitud rellena.
size_t rellenar(const uint8_t *datos, size_t largo, uint8_t *salida);
// Longitud de los datos sin el relleno; false si el relleno es inválido (la tarjeta respondería 91 1E).
bool quitarRelleno(const uint8_t *datos, size_t largo, size_t &largoClaro);

void rotarIzquierda(const uint8_t entrada[TAM_BLOQUE], uint8_t salida[TAM_BLOQUE]);
void rotarDerecha(const uint8_t entrada[TAM_BLOQUE], uint8_t salida[TAM_BLOQUE]);

// Claves de sesión (SesAuthENCKey, SesAuthMACKey) a partir de la clave usada y RndA/RndB (DS §9.1.7)
void clavesSesion(const uint8_t clave[TAM_CLAVE], const uint8_t rndA[TAM_BLOQUE], const uint8_t rndB[TAM_BLOQUE],
                  uint8_t claveEnc[TAM_CLAVE], uint8_t claveMac[TAM_CLAVE]);

// Estado de la mensajería segura tras AuthenticateEV2First. A diferencia de la `Sesion` inmutable de Python,
// avanzar() incrementa el CmdCtr en el sitio: el comando se calcula con el CmdCtr actual y la respuesta con el
// siguiente (DS §9.1.2), así que macRespuesta/cifrarRespuesta se llaman DESPUÉS de avanzar().
struct Sesion {
  uint8_t claveEnc[TAM_CLAVE];
  uint8_t claveMac[TAM_CLAVE];
  uint8_t ti[TAM_TI];
  uint16_t cmdCtr;

  void iniciar(const uint8_t enc[TAM_CLAVE], const uint8_t mac[TAM_CLAVE], const uint8_t tiTarjeta[TAM_TI],
               uint16_t ctr = 0);
  // Borra las claves (mbedtls_platform_zeroize): el compilador no puede optimizarlo.
  void borrar();

  // Con CmdCtr = FFFFh la tarjeta rechaza el siguiente comando (DS §9.1.2)
  bool agotada() const { return cmdCtr == CMDCTR_MAXIMO; }
  // false (sin cambios) si ya está agotada
  bool avanzar();

  // IV de un comando (etiqueta A5 5A) o de una respuesta (5A A5): AES-ECB(enc, etiqueta || TI || CmdCtr LE || 0^8)
  void ivComando(uint8_t iv[TAM_BLOQUE]) const;
  void ivRespuesta(uint8_t iv[TAM_BLOQUE]) const;

  // MAC(INS || CmdCtr || TI || cabecera || datos), con `datos` ya cifrados en CommMode.Full. false si no cabe.
  bool macComando(uint8_t ins, const uint8_t *cabecera, size_t lenCabecera, const uint8_t *datos, size_t lenDatos,
                  uint8_t mac[TAM_MAC]) const;
  // MAC(codigo || CmdCtr || TI || datos): sobre la sesión ya avanzada. false si no cabe.
  bool macRespuesta(uint8_t codigo, const uint8_t *datos, size_t lenDatos, uint8_t mac[TAM_MAC]) const;

  // Cifra con relleno; `salida` necesita largo + 16 B. Devuelve la longitud cifrada (múltiplo de 16).
  size_t cifrarComando(const uint8_t *datos, size_t largo, uint8_t *salida) const;
  size_t cifrarRespuesta(const uint8_t *datos, size_t largo, uint8_t *salida) const;
  // Descifra EN EL SITIO y quita el relleno; `largoClaro` es la longitud de los datos. false si la longitud no es
  // múltiplo de 16, está vacío o el relleno es inválido.
  bool descifrarComando(uint8_t *datos, size_t largo, size_t &largoClaro) const;
  bool descifrarRespuesta(uint8_t *datos, size_t largo, size_t &largoClaro) const;
};

}  // namespace ev2
}  // namespace tt
