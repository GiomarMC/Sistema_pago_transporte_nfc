#include "SistemaArchivosCifrado.h"

#include <stdio.h>
#include <string.h>

#include <algorithm>
#if defined(__cpp_exceptions)
#include <exception>
#endif

namespace {

constexpr size_t B = SistemaArchivosCifrado::TAM_BLOQUE;
constexpr size_t D = SistemaArchivosCifrado::TAM_DATOS;
constexpr uint8_t MAGIA = 0xD5, VERSION = 0x10;  // id[0]; id[1] = VERSION | sombra
// Posiciones dentro del bloque de 512 B
constexpr size_t O_DATOS = 8, O_CONTADOR = 496, O_USADOS = 500, O_SAL = 502, O_ETIQUETA = 504;
constexpr size_t TAM_ETIQUETA = 8;
constexpr uint32_t MAX_INDICE = 0xFFFFFF;  // el índice del bloque ocupa 3 bytes del nonce (~8 GB)
constexpr size_t TROZO_MIGRACION = 512;
constexpr size_t MAX_SOBRESCRIBIR = 64 * 1024;  // hasta este tamaño el original en claro se sobrescribe con ceros

void pon32(uint8_t *p, uint32_t v) {
  for (int i = 0; i < 4; i++) p[i] = v >> (8 * i);
}
uint32_t lee32(const uint8_t *p) {
  return p[0] | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
uint16_t lee16(const uint8_t *p) { return p[0] | (uint16_t(p[1]) << 8); }

bool termina(const char *s, const char *fin) {
  const size_t a = strlen(s), b = strlen(fin);
  return a >= b && strcmp(s + a - b, fin) == 0;
}

}  // namespace

// --- Un archivo cifrado abierto ---------------------------------------------------------------------------------

class ArchivoCifrado : public Archivo {
 public:
  ArchivoCifrado(SistemaArchivosCifrado &c, std::unique_ptr<Archivo> f, Modo modo, const char *ruta)
      : c_(c), f_(std::move(f)), modo_(modo) {
    snprintf(ruta_, sizeof(ruta_), "%s", ruta);
  }
  ~ArchivoCifrado() override {
    if (modo_ == Modo::LECTURA || !sucio_) return;
#if defined(__cpp_exceptions)
    if (std::uncaught_exceptions() > 0) return;  // un corte de energía en curso: lo que falta por escribir se pierde
#endif
    volcar();  // como al cerrar un archivo de stdio: lo escrito llega a la tarjeta, aunque nadie cuente con ello
  }

  // Un archivo nuevo (vacío): id al azar
  void nuevo(bool sombra) {
    c_.azar_(id_, sizeof(id_));
    id_[0] = MAGIA;
    id_[1] = VERSION | (sombra ? 1 : 0);
    sombra_ = sombra;
    fisico_ = 0;
    tam_ = 0;
  }

  // Un archivo que ya existe: reconoce el formato, toma su id y deja en caché el último bloque. false si no sirve (en
  // c_.fallo_ va el motivo)
  bool existente() {
    fisico_ = f_->tamano();
    if (fisico_ < B) {  // vacío, o un corte a mitad del primer bloque: no hay nada confirmado
      nuevo(SistemaArchivosCifrado::conSombra(ruta_));
      return true;
    }
    if (!f_->leerEn(0, id_, sizeof(id_))) {
      c_.fallo_ = SistemaArchivosCifrado::Fallo::ES;
      return false;
    }
    if (id_[0] != MAGIA || (id_[1] & 0xFE) != VERSION) {
      c_.fallo_ = SistemaArchivosCifrado::Fallo::MAC;
      c_.avisar("# microSD: %s no está cifrado (o está dañado)", ruta_);
      return false;
    }
    sombra_ = id_[1] & 1;
    const size_t paso = sombra_ ? 2 * B : B;
    uint32_t ultimo = (fisico_ - 1) / paso;
    // Un bloque nuevo cuya primera escritura se cortó: ocupa menos de un hueco y nunca llegó a confirmarse
    const bool cortado = fisico_ - size_t(ultimo) * paso <= (sombra_ ? B : B - 1);
    if (!leerBloque(ultimo)) {
      if (c_.fallo_ == SistemaArchivosCifrado::Fallo::ES) return false;
      if (ultimo > 0 && cortado) {
        fisico_ = size_t(ultimo) * paso;  // se descarta y se sigue desde el bloque anterior
        c_.avisar("# microSD: bloque manipulado o dañado en %s (el último, que no llegó a confirmarse: se descarta)", ruta_);
        ultimo--;
        c_.fallo_ = SistemaArchivosCifrado::Fallo::NINGUNO;
        if (!leerBloque(ultimo)) return fallaManipulado();
      } else {
        return fallaManipulado();
      }
    }
    idx_ = ultimo;
    tam_ = size_t(ultimo) * D + usados_;
    return true;
  }

  size_t tamano() override { return tam_; }

  bool leerEn(size_t pos, void *destino, size_t n) override {
    if ((modo_ != Modo::LECTURA && modo_ != Modo::EDITAR) || n > tam_ || pos > tam_ - n) return false;
    uint8_t *d = static_cast<uint8_t *>(destino);
    while (n > 0) {
      const size_t resto = pos % D, k = std::min(n, D - resto);
      if (!cargar(pos / D)) return false;
      memcpy(d, b_ + O_DATOS + resto, k);
      d += k;
      pos += k;
      n -= k;
    }
    return true;
  }
  bool agregar(const void *origen, size_t n) override {
    return (modo_ == Modo::NUEVO || modo_ == Modo::ABRIR) && poner(tam_, origen, n);
  }
  bool escribirEn(size_t pos, const void *origen, size_t n) override {
    if (modo_ != Modo::EDITAR) return false;
    static const uint8_t ceros[64] = {0};
    while (tam_ < pos) {  // más allá del final: el hueco se rellena con ceros
      if (!poner(tam_, ceros, std::min(sizeof(ceros), pos - tam_))) return false;
    }
    return poner(pos, origen, n);
  }
  bool vaciar() override {
    if (modo_ == Modo::LECTURA) return false;
    return volcar() && f_->vaciar();
  }

 private:
  bool fallaManipulado() {
    c_.fallo_ = SistemaArchivosCifrado::Fallo::MAC;
    c_.avisar("# microSD: bloque manipulado o dañado en %s", ruta_);
    return false;
  }

  // Escribe n bytes desde pos (que no pasa del final) en la caché, bloque a bloque
  bool poner(size_t pos, const void *origen, size_t n) {
    const uint8_t *s = static_cast<const uint8_t *>(origen);
    while (n > 0) {
      const size_t resto = pos % D, k = std::min(n, D - resto);
      if (pos / D > MAX_INDICE || !cargar(pos / D)) return false;
      memcpy(b_ + O_DATOS + resto, s, k);
      if (resto + k > usados_) usados_ = resto + k;
      sucio_ = true;
      s += k;
      pos += k;
      n -= k;
      if (pos > tam_) tam_ = pos;
    }
    return true;
  }

  // Deja en la caché el bloque `indice` (volcando antes el que hubiera sucio)
  bool cargar(size_t indice) {
    if (idx_ >= 0 && size_t(idx_) == indice) return true;
    if (!volcar()) return false;
    idx_ = -1;
    const size_t paso = sombra_ ? 2 * B : B;
    if (indice * paso >= fisico_) {  // todavía no está en la tarjeta
      memset(b_, 0, B);
      memcpy(b_, id_, sizeof(id_));
      usados_ = 0;
      enTarjeta_ = false;
      contador_ = 0;
    } else if (!leerBloque(indice)) {
      if (c_.fallo_ == SistemaArchivosCifrado::Fallo::MAC) fallaManipulado();
      return false;
    }
    idx_ = static_cast<long>(indice);
    return true;
  }

  // Lee el bloque de la tarjeta a b_ y lo descifra: de los dos huecos, el válido de mayor contador
  bool leerBloque(size_t indice) {
    const size_t paso = sombra_ ? 2 * B : B, base = indice * paso;
    const bool hay0 = base + B <= fisico_, hay1 = sombra_ && base + 2 * B <= fisico_;
    bool v0 = false, v1 = false;
    uint8_t otro[B];
    if (hay0) {
      if (!f_->leerEn(base, b_, B)) {
        c_.fallo_ = SistemaArchivosCifrado::Fallo::ES;
        return false;
      }
      v0 = c_.valido(b_, indice, id_);
    }
    if (hay1) {
      if (!f_->leerEn(base + B, otro, B)) {
        c_.fallo_ = SistemaArchivosCifrado::Fallo::ES;
        return false;
      }
      v1 = c_.valido(otro, indice, id_);
    }
    if (!v0 && !v1) {
      c_.fallo_ = SistemaArchivosCifrado::Fallo::MAC;
      return false;
    }
    if (v1 && (!v0 || lee32(otro + O_CONTADOR) > lee32(b_ + O_CONTADOR))) memcpy(b_, otro, B);
    contador_ = lee32(b_ + O_CONTADOR);
    usados_ = lee16(b_ + O_USADOS);
    enTarjeta_ = true;
    c_.abrirBloque(b_, indice);
    return true;
  }

  // Cifra y escribe el bloque de la caché si está sucio, en el hueco que no tiene la versión vigente
  bool volcar() {
    if (!sucio_) return true;
    if (contador_ == 0xFFFFFFFFu && enTarjeta_) return false;
    const uint32_t cont = enTarjeta_ ? contador_ + 1 : 0;
    const size_t paso = sombra_ ? 2 * B : B;
    const size_t donde = size_t(idx_) * paso + (sombra_ ? (cont & 1) * B : 0);
    pon32(b_ + O_CONTADOR, cont);
    b_[O_USADOS] = usados_;
    b_[O_USADOS + 1] = usados_ >> 8;
    c_.azar_(b_ + O_SAL, 2);  // sal nueva en cada escritura: un corte no hace repetir el nonce con otros datos
    c_.sellar(b_, idx_);
    const bool ok = f_->escribirEn(donde, b_, B);
    c_.abrirBloque(b_, idx_);  // vuelve a quedar en claro en la caché
    if (!ok) return false;
    contador_ = cont;
    enTarjeta_ = true;
    sucio_ = false;
    if (donde + B > fisico_) fisico_ = donde + B;
    return true;
  }

  SistemaArchivosCifrado &c_;
  std::unique_ptr<Archivo> f_;
  Modo modo_;
  char ruta_[48];
  uint8_t id_[8] = {0};
  bool sombra_ = false;
  size_t tam_ = 0;     // tamaño lógico
  size_t fisico_ = 0;  // hasta dónde llega lo escrito en la tarjeta
  long idx_ = -1;      // bloque en caché (-1: ninguno)
  uint32_t contador_ = 0;  // contador de la versión del bloque en caché que hay en la tarjeta
  uint16_t usados_ = 0;
  bool enTarjeta_ = false, sucio_ = false;
  uint8_t b_[B] = {0};
};

// --- La capa --------------------------------------------------------------------------------------------------

SistemaArchivosCifrado::SistemaArchivosCifrado(SistemaArchivos &base, Azar azar, Aviso aviso)
    : base_(base), azar_(azar), aviso_(aviso) {
  mbedtls_aes_init(&aes_);
  mbedtls_md_init(&md_);
}

SistemaArchivosCifrado::~SistemaArchivosCifrado() {
  mbedtls_aes_free(&aes_);
  mbedtls_md_free(&md_);
}

bool SistemaArchivosCifrado::iniciar(const uint8_t claveSd[32]) {
  listo_ = false;
  const mbedtls_md_info_t *sha = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  if (!sha) return false;
  uint8_t kEnc[32], kMac[32];
  static const char ENC[] = "subepe-sd-cifrado", MAC[] = "subepe-sd-etiqueta";
  if (mbedtls_md_hmac(sha, claveSd, 32, reinterpret_cast<const uint8_t *>(ENC), sizeof(ENC) - 1, kEnc) != 0 ||
      mbedtls_md_hmac(sha, claveSd, 32, reinterpret_cast<const uint8_t *>(MAC), sizeof(MAC) - 1, kMac) != 0)
    return false;
  if (mbedtls_aes_setkey_enc(&aes_, kEnc, 256) != 0) return false;
  if (mdListo_) {
    mbedtls_md_free(&md_);
    mbedtls_md_init(&md_);
  }
  mdListo_ = false;
  if (mbedtls_md_setup(&md_, sha, 1) != 0 || mbedtls_md_hmac_starts(&md_, kMac, 32) != 0) return false;
  mdListo_ = true;
  memset(kEnc, 0, sizeof(kEnc));
  memset(kMac, 0, sizeof(kMac));
  listo_ = true;
  return true;
}

void SistemaArchivosCifrado::avisar(const char *formato, const char *ruta) {
  if (!aviso_) return;
  char t[120];
  snprintf(t, sizeof(t), formato, ruta);
  aviso_(t);
}

bool SistemaArchivosCifrado::conSombra(const char *ruta) {
  char r[96];
  snprintf(r, sizeof(r), "%s", ruta);
  if (termina(r, ".cif")) r[strlen(r) - 4] = 0;
  return !(strncmp(r, "/lista_negra", 12) == 0 || strncmp(r, "/ajenos/", 8) == 0 || strncmp(r, "/firmados/", 10) == 0 ||
           termina(r, ".txt"));
}

bool SistemaArchivosCifrado::formatoCifrado(const uint8_t *b) {
  return b[0] == MAGIA && (b[1] & 0xFE) == VERSION && lee16(b + O_USADOS) <= D;
}

void SistemaArchivosCifrado::etiqueta(const uint8_t *bloque, uint32_t indice, uint8_t salida[8]) {
  uint8_t i[4], completa[32];
  pon32(i, indice);
  mbedtls_md_hmac_update(&md_, i, sizeof(i));
  mbedtls_md_hmac_update(&md_, bloque, O_ETIQUETA);
  mbedtls_md_hmac_finish(&md_, completa);
  mbedtls_md_hmac_reset(&md_);
  memcpy(salida, completa, TAM_ETIQUETA);
}

bool SistemaArchivosCifrado::valido(const uint8_t *b, uint32_t indice, const uint8_t *id) {
  if (!formatoCifrado(b) || (id && memcmp(b, id, 8) != 0)) return false;
  uint8_t e[TAM_ETIQUETA];
  etiqueta(b, indice, e);
  return memcmp(e, b + O_ETIQUETA, TAM_ETIQUETA) == 0;
}

// AES-CTR en su sitio. Nonce: 6 bytes aleatorios del id | índice (3) | contador (4) | sal (2) | n.º de bloque AES (1)
void SistemaArchivosCifrado::ctr(uint8_t *b, uint32_t indice) {
  uint8_t nonce[16], flujo[16];
  memcpy(nonce, b + 2, 6);
  nonce[6] = indice >> 16;
  nonce[7] = indice >> 8;
  nonce[8] = indice;
  for (int i = 0; i < 4; i++) nonce[9 + i] = b[O_CONTADOR + 3 - i];
  nonce[13] = b[O_SAL];
  nonce[14] = b[O_SAL + 1];
  nonce[15] = 0;
  size_t desde = 0;
  mbedtls_aes_crypt_ctr(&aes_, D, &desde, nonce, flujo, b + O_DATOS, b + O_DATOS);
}

void SistemaArchivosCifrado::sellar(uint8_t *b, uint32_t indice) {
  ctr(b, indice);
  etiqueta(b, indice, b + O_ETIQUETA);
}

void SistemaArchivosCifrado::abrirBloque(uint8_t *b, uint32_t indice) { ctr(b, indice); }

void SistemaArchivosCifrado::costePuro(uint8_t bloque[TAM_BLOQUE]) {
  sellar(bloque, 1);
  abrirBloque(bloque, 1);
}

std::unique_ptr<Archivo> SistemaArchivosCifrado::abrir(const char *ruta, Modo modo) {
  if (!listo_) return nullptr;
  fallo_ = Fallo::NINGUNO;
  std::unique_ptr<Archivo> f;
  switch (modo) {
    case Modo::LECTURA:
    case Modo::EDITAR:
      f = base_.abrir(ruta, modo);
      break;
    case Modo::NUEVO:
      f = base_.abrir(ruta, Modo::NUEVO);
      break;
    case Modo::ABRIR:  // por debajo se abre para leer y escribir (hay que releer el último bloque), así que antes se crea
      if (!base_.existe(ruta) && !base_.abrir(ruta, Modo::ABRIR)) return nullptr;
      f = base_.abrir(ruta, Modo::EDITAR);
      break;
  }
  if (!f) {
    fallo_ = Fallo::ES;
    return nullptr;
  }
  std::unique_ptr<ArchivoCifrado> a(new ArchivoCifrado(*this, std::move(f), modo, ruta));
  if (modo == Modo::NUEVO) a->nuevo(conSombra(ruta));
  else if (!a->existente()) return nullptr;
  return std::unique_ptr<Archivo>(a.release());
}

// --- Migración ------------------------------------------------------------------------------------------------

SistemaArchivosCifrado::Estado SistemaArchivosCifrado::clasificar(const char *ruta) {
  if (!base_.existe(ruta)) return Estado::NO_EXISTE;
  auto f = base_.abrir(ruta, Modo::LECTURA);
  if (!f) return Estado::ERROR_LECTURA;
  const size_t n = f->tamano();
  if (n == 0) return Estado::VACIO;
  uint8_t b[B];
  if (n < B) {  // demasiado corto para ser un bloque cifrado
    uint8_t x;
    return f->leerEn(0, &x, 1) ? Estado::CLARO : Estado::ERROR_LECTURA;
  }
  if (!f->leerEn(0, b, B)) return Estado::ERROR_LECTURA;
  if (!formatoCifrado(b)) return Estado::CLARO;
  if (!listo_) return Estado::ILEGIBLE;
  if (valido(b, 0, nullptr)) return Estado::CIFRADO;
  if (b[1] & 1) {  // con sombra: el primer hueco puede estar a medias y el vigente ser el segundo
    if (n >= 2 * B && f->leerEn(B, b, B) && formatoCifrado(b) && valido(b, 0, nullptr)) return Estado::CIFRADO;
  }
  return Estado::ILEGIBLE;
}

bool SistemaArchivosCifrado::convertir(const char *ruta) {
  char tmp[100], claro[100];
  if (snprintf(tmp, sizeof(tmp), "%s.cif", ruta) >= (int)sizeof(tmp) ||
      snprintf(claro, sizeof(claro), "%s.claro", ruta) >= (int)sizeof(claro))
    return false;
  if (base_.existe(tmp)) base_.borrar(tmp);
  if (base_.existe(claro)) borrarClaro(claro);
  size_t total = 0;
  {
    auto origen = base_.abrir(ruta, Modo::LECTURA);
    auto destino = abrir(tmp, Modo::NUEVO);
    if (!origen || !destino) return false;
    total = origen->tamano();
    uint8_t t[TROZO_MIGRACION];
    for (size_t pos = 0; pos < total; pos += sizeof(t)) {
      const size_t k = std::min(sizeof(t), total - pos);
      if (!origen->leerEn(pos, t, k) || !destino->agregar(t, k)) return false;
      if (latido_ && (pos / sizeof(t)) % 32 == 0) latido_();
    }
    if (!destino->vaciar()) return false;
  }
  {  // comprobación: lo cifrado, leído de vuelta, es igual al original
    auto origen = base_.abrir(ruta, Modo::LECTURA);
    auto copia = abrir(tmp, Modo::LECTURA);
    if (!origen || !copia || copia->tamano() != total) return false;
    uint8_t x[TROZO_MIGRACION], y[TROZO_MIGRACION];
    for (size_t pos = 0; pos < total; pos += sizeof(x)) {
      const size_t k = std::min(sizeof(x), total - pos);
      if (!origen->leerEn(pos, x, k) || !copia->leerEn(pos, y, k) || memcmp(x, y, k) != 0) return false;
      if (latido_ && (pos / sizeof(x)) % 32 == 0) latido_();
    }
  }
  // El original pasa a *.claro y el cifrado ocupa su sitio; después el claro se sobrescribe y se borra. Un corte entre
  // medias lo recupera revisar() (que trata *.cif y *.claro)
  if (!base_.renombrar(ruta, claro)) return false;
  if (!base_.renombrar(tmp, ruta)) return false;
  borrarClaro(claro);
  return true;
}

// Que el texto en claro (claves, redes) no quede en sectores libres: se sobrescribe con ceros (hasta cierto tamaño)
void SistemaArchivosCifrado::borrarClaro(const char *ruta) {
  size_t total = 0;
  {
    auto o = base_.abrir(ruta, Modo::EDITAR);
    if (o && (total = o->tamano()) > 0 && total <= MAX_SOBRESCRIBIR) {
      uint8_t ceros[TROZO_MIGRACION] = {0};
      for (size_t pos = 0; pos < total; pos += sizeof(ceros)) o->escribirEn(pos, ceros, std::min(sizeof(ceros), total - pos));
      o->vaciar();
    }
  }
  base_.borrar(ruta);
}

SistemaArchivosCifrado::Resultado SistemaArchivosCifrado::revisar(const char *ruta, bool aceptarClaro) {
  const bool esCif = termina(ruta, ".cif"), esClaro = termina(ruta, ".claro");
  if (esCif || esClaro) {  // lo que dejó una conversión cortada
    char original[100];
    snprintf(original, sizeof(original), "%s", ruta);
    original[strlen(original) - (esCif ? 4 : 6)] = 0;
    if (esClaro) {
      if (base_.existe(original)) borrarClaro(ruta);  // el cifrado ya ocupa su sitio: solo falta borrar el claro
      else base_.renombrar(ruta, original);           // no llegó a ocupar su sitio: el original vuelve a su nombre
      return Resultado::DESCARTADO;
    }
    if (base_.existe(original)) {  // el original sigue ahí: se rehace desde cero
      base_.borrar(ruta);
      return Resultado::DESCARTADO;
    }
    // Sin original: solo se renombra después de comprobar el temporal, así que está completo
    bool completo = false;
    if (clasificar(ruta) == Estado::CIFRADO) completo = abrir(ruta, Modo::LECTURA) != nullptr;
    if (completo && base_.renombrar(ruta, original)) return Resultado::CONVERTIDO;
    base_.borrar(ruta);
    return Resultado::DESCARTADO;
  }
  switch (clasificar(ruta)) {
    case Estado::NO_EXISTE:
      return Resultado::SIN_ARCHIVO;
    case Estado::VACIO:
      return Resultado::BIEN;
    case Estado::ERROR_LECTURA:
      return Resultado::ERROR;
    case Estado::CLARO:
      if (aceptarClaro) return convertir(ruta) ? Resultado::CONVERTIDO : Resultado::ERROR;
      avisar("# microSD: %s estaba en claro y no se esperaba: se descarta", ruta);
      base_.borrar(ruta);
      return Resultado::DESCARTADO;
    case Estado::ILEGIBLE:
      avisar("# microSD: %s no se puede leer con la clave de esta placa: se empieza de cero", ruta);
      base_.borrar(ruta);
      return Resultado::DESCARTADO;
    case Estado::CIFRADO:
      break;
  }
  // El primer bloque vale; falta el último (el tamaño sale de él)
  if (abrir(ruta, Modo::LECTURA)) return Resultado::BIEN;
  if (fallo_ == Fallo::ES) return Resultado::ERROR;
  avisar("# microSD: %s dañado o manipulado: se empieza de cero", ruta);
  base_.borrar(ruta);
  return Resultado::DESCARTADO;
}
