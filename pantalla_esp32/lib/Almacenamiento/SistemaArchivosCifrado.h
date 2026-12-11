// Capa que cifra y autentica todo lo que el almacenamiento guarda en la microSD (#microsd-cifrada).
//
// Si alguien roba la microSD de un validador no debe poder leer ni cambiar nada: todo va cifrado con una clave que solo
// está en la NVS de esa placa (k_sd). Es un decorador de SistemaArchivos: las clases de almacenamiento no se enteran
// (mismas posiciones, mismo tamaño, mismos modos), y en el ordenador se prueba con FsFalso.
//
// Formato: el archivo se parte en bloques físicos de 512 B, alineados con los sectores de la microSD:
//   id(8) | datos(488) | contador(4) | usados(2) | sal(2) | etiqueta(8)
//   id: 0xD5, versión|sombra, y 6 bytes al azar que identifican el archivo (van en todos sus bloques; renombrar no los
//       cambia, así que .tmp -> .bin sigue valiendo). Con ellos se reconoce un archivo cifrado sin la clave.
//   datos: AES-256-CTR (hardware), con el contador de bloque (6 bytes del id | índice del bloque | contador | sal | n).
//   etiqueta: HMAC-SHA256 truncado a 8 bytes de (índice del bloque | todo lo anterior): ni se puede cambiar un byte, ni
//       mover un bloque a otro sitio o a otro archivo (otro id), ni cambiar los bytes usados.
// Un bloque suelto de un archivo se puede volver a una versión anterior suya (no hay contador global): no se detecta.
//
// Archivos "con sombra" (todos menos las listas grandes, los paquetes y los .txt): cada bloque lógico ocupa dos huecos
// físicos seguidos y cada escritura va al hueco que NO tiene la versión vigente (la de mayor contador). Así un corte de
// energía a mitad de escribir un bloque deja intacta la versión anterior: sin esto se perderían los registros ya
// confirmados de un bloque de eventos.bin (con 488 B por bloque caben ~7 registros), y las dos ranuras de ArchivoRanuras
// podrían compartir bloque. Cuesta el doble de espacio y leer 1024 B al cargar un bloque.
//
// Caché: cada archivo abierto guarda UN bloque descifrado (512 B, lo mismo que antes era el búfer de stdio). Escribir
// 64 B dentro del bloque en caché no toca la microSD; el bloque sucio se cifra y se escribe en vaciar() o al pasar a
// otro bloque. Los contextos de mbedtls son de la capa (sin montón por operación). NO es segura entre tareas: se usa
// solo desde loop().
#pragma once

#include <mbedtls/aes.h>
#include <mbedtls/md.h>

#include "Archivos.h"

class SistemaArchivosCifrado : public SistemaArchivos {
 public:
  static constexpr size_t TAM_BLOQUE = 512;
  static constexpr size_t TAM_DATOS = 488;
  using Azar = void (*)(uint8_t *destino, size_t n);  // bytes aleatorios (esp_fill_random en la placa)
  using Aviso = void (*)(const char *texto);          // registro de avisos (un renglón por llamada)

  SistemaArchivosCifrado(SistemaArchivos &base, Azar azar, Aviso aviso = nullptr);
  ~SistemaArchivosCifrado() override;
  SistemaArchivosCifrado(const SistemaArchivosCifrado &) = delete;
  SistemaArchivosCifrado &operator=(const SistemaArchivosCifrado &) = delete;

  // Deriva las claves de cifrado y de etiqueta de k_sd. Hasta entonces abrir() falla.
  // Función que se llama de vez en cuando durante una conversión larga (para alimentar el perro guardián)
  void latido(void (*f)()) { latido_ = f; }
  bool iniciar(const uint8_t claveSd[32]);
  bool listo() const { return listo_; }

  std::unique_ptr<Archivo> abrir(const char *ruta, Modo modo) override;
  bool existe(const char *ruta) override { return base_.existe(ruta); }
  bool borrar(const char *ruta) override { return base_.borrar(ruta); }
  bool renombrar(const char *de, const char *a) override { return base_.renombrar(de, a); }
  bool crearCarpeta(const char *carpeta) override { return base_.crearCarpeta(carpeta); }
  bool listar(const char *carpeta, std::vector<std::string> &nombres) override { return base_.listar(carpeta, nombres); }

  // --- Migración: de los archivos en claro de versiones anteriores al formato cifrado ---------------------------------
  enum class Estado : uint8_t {
    NO_EXISTE,
    VACIO,         // 0 bytes: vale como cifrado vacío
    CIFRADO,       // formato cifrado y la etiqueta cuadra con la clave de esta placa
    CLARO,         // no tiene el formato cifrado (un archivo de una versión anterior)
    ILEGIBLE,      // tiene el formato cifrado pero la etiqueta no cuadra (otra placa, NVS borrada, manipulado o dañado)
    ERROR_LECTURA  // la microSD no contestó: no se puede decir nada
  };
  Estado clasificar(const char *ruta);
  // Pasa un archivo CLARO a cifrado: escribe <ruta>.cif cifrado, lo comprueba contra el original, sobrescribe con ceros
  // el original (si es pequeño, para no dejar la clave en sectores libres), lo borra y renombra. Un corte en medio se
  // recupera con revisar().
  bool convertir(const char *ruta);
  enum class Resultado : uint8_t { BIEN, CONVERTIDO, DESCARTADO, SIN_ARCHIVO, ERROR };
  // Deja el archivo en un estado utilizable: lo cifrado válido se queda; lo claro se convierte (si aceptarClaro) o se
  // borra; lo ilegible se borra (se empieza de cero); ante un error de lectura no se toca. Los *.cif que dejó un corte
  // se completan o se borran.
  Resultado revisar(const char *ruta, bool aceptarClaro);

  // Cifra, pone la etiqueta y descifra un bloque de 512 B en su sitio: solo para medir el coste puro (prueba de tiempos)
  void costePuro(uint8_t bloque[TAM_BLOQUE]);

  // Dónde lleva sombra un archivo (por el nombre con que se crea; el sufijo .cif de la migración no cuenta)
  static bool conSombra(const char *ruta);

 private:
  friend class ArchivoCifrado;
  enum class Fallo : uint8_t { NINGUNO, ES, MAC };

  static bool formatoCifrado(const uint8_t *bloque);  // por el id y los usados, sin clave
  bool valido(const uint8_t *bloque, uint32_t indice, const uint8_t *id);
  void sellar(uint8_t *bloque, uint32_t indice);  // cifra los datos en su sitio y pone la etiqueta
  void abrirBloque(uint8_t *bloque, uint32_t indice);  // descifra los datos en su sitio
  void ctr(uint8_t *bloque, uint32_t indice);
  void etiqueta(const uint8_t *bloque, uint32_t indice, uint8_t salida[8]);
  void avisar(const char *formato, const char *ruta);
  void borrarClaro(const char *ruta);

  SistemaArchivos &base_;
  Azar azar_;
  Aviso aviso_;
  void (*latido_)() = nullptr;
  bool listo_ = false;
  bool aesListo_ = false, mdListo_ = false;
  mbedtls_aes_context aes_;
  mbedtls_md_context_t md_;
  Fallo fallo_ = Fallo::NINGUNO;  // por qué falló el último abrir()
};
