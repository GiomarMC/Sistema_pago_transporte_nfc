// Contrato C3 en C++: lo que el validador necesita de una tarjeta de transporte, sea NTAG 424 DNA o (más adelante)
// otra (M1-07, #41). Traducción de transporte/tarjeta/base.py (TarjetaFisica y ErrorTarjeta).
//
// El Python usa excepciones; aquí cada operación devuelve un ErrorTarjeta (OK = bien). Los nombres son los de
// docs/contratos/vectores_424.json, que fijan las pruebas. Las longitudes se pasan explícitas para poder
// reproducir los casos PARAMETRO (cabecera de 23 B, registro de 19 B, índice 2) sin salirse del búfer.
//
// Sin dependencias (ni Arduino ni Formato.h): compila en el ordenador. Los tamaños llevan nombres propios para no
// chocar con tt::TAM_AREA, TAM_CABECERA y TAM_REGISTRO de Formato.h (valen lo mismo; Formato.h es la referencia).
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace tt {

constexpr size_t TAM_AREA_TARJETA = 72;      // archivo 03 completo: cabecera + registros
constexpr size_t TAM_CABECERA_TARJETA = 24;  // en el offset 0
constexpr size_t TAM_REGISTRO_TARJETA = 20;
constexpr size_t OFFSET_REGISTRO_TARJETA[2] = {32, 52};  // registro A y B dentro del área

enum class ErrorTarjeta : uint8_t {
  OK,
  SIN_RESPUESTA,            // el canal no devolvió nada: tarjeta retirada
  AUTENTICACION_RECHAZADA,  // AuthenticateEV2First rechazado o con respuesta de tamaño inválido
  TARJETA_AJENA,            // aceptó la clave pero no probó conocerla (RndA devuelto no coincide)
  COMANDO_RECHAZADO,        // SW distinto de 9100 (nativos) o 9000 (ISOSelectFile): ver ultimoSw()
  INTEGRIDAD,               // MAC de la respuesta incorrecto, respuesta sin MAC o relleno inválido
  VERIFICACION,             // la relectura tras escribirRegistro no coincide con lo escrito
  SIN_SESION,               // hace falta autenticar antes (un error también pierde la sesión)
  PARAMETRO,                // índice de registro o longitud de datos inválidos (sin tráfico)
  RESPUESTA_INVALIDA,       // respuesta de menos de 2 bytes o ReadData con longitud distinta de la pedida
};

inline const char *describir(ErrorTarjeta e) {
  switch (e) {
    case ErrorTarjeta::OK: return "ok";
    case ErrorTarjeta::SIN_RESPUESTA: return "la tarjeta no responde (retirada)";
    case ErrorTarjeta::AUTENTICACION_RECHAZADA: return "la tarjeta rechazó la autenticación";
    case ErrorTarjeta::TARJETA_AJENA: return "la tarjeta no prueba conocer la clave";
    case ErrorTarjeta::COMANDO_RECHAZADO: return "la tarjeta rechazó el comando";
    case ErrorTarjeta::INTEGRIDAD: return "respuesta con MAC o relleno incorrectos";
    case ErrorTarjeta::VERIFICACION: return "la relectura no coincide con lo escrito";
    case ErrorTarjeta::SIN_SESION: return "hace falta autenticar antes";
    case ErrorTarjeta::PARAMETRO: return "índice o longitud inválidos";
    case ErrorTarjeta::RESPUESTA_INVALIDA: return "respuesta de la tarjeta con formato inválido";
  }
  return "?";
}

class TarjetaFisica {
 public:
  virtual ~TarjetaFisica() = default;

  virtual const uint8_t *uid() const = 0;
  virtual size_t lenUid() const = 0;

  // Abre la sesión de lectura (K1)
  virtual ErrorTarjeta autenticar() = 0;
  // Lee el área completa (TAM_AREA_TARJETA bytes) en `salida`; SIN_SESION si no se autenticó
  virtual ErrorTarjeta leerArea(uint8_t salida[TAM_AREA_TARJETA]) = 0;
  // `len` debe ser TAM_CABECERA_TARJETA (si no, PARAMETRO). Cambia a la clave de escritura si hace falta.
  virtual ErrorTarjeta escribirCabecera(const uint8_t *datos, size_t len) = 0;
  // indice 0 (A) o 1 (B), `len` = TAM_REGISTRO_TARJETA; relee y compara (VERIFICACION si no coincide)
  virtual ErrorTarjeta escribirRegistro(int indice, const uint8_t *datos, size_t len) = 0;
  // Contador de lecturas anti-clonación: false si la tarjeta no tiene (la 424 no lo necesita: la autenticación
  // AES mutua ya prueba que es la original)
  virtual bool contador(uint32_t &valor) = 0;
  // Pierde la autenticación, como un toque nuevo
  virtual ErrorTarjeta reiniciarSesion() = 0;
  // SW (p. ej. 0x919D) de la última operación que dio COMANDO_RECHAZADO; 0 si no hubo
  virtual uint16_t ultimoSw() const = 0;
};

}  // namespace tt
