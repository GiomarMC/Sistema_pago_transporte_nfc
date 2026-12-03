// Texto de la sección Reposición de «Mi tarjeta» para la tarjeta que se muestra. Solo cuenta su propia
// solicitud (o la que la entregó como reemplazo): una reposición ya entregada de otra tarjeta no debe
// ocultar el botón ni repetirse. `ayuda` dice si mostrar «Cuando esté lista, recógela…».
export function estadoReposicion(tarjeta, solicitudes) {
  const propia = tarjeta ? solicitudes.find(s => s.tarjeta_id === tarjeta.id) : undefined;
  const bloqueada = tarjeta?.estado === 'bloqueada';
  if (propia?.estado === 'solicitada') return {texto: 'Reposición solicitada. Te avisaremos cuando esté lista.', solicitar: false, ayuda: true};
  if (propia?.estado === 'lista') return {texto: 'Tu tarjeta de reemplazo está lista. Recógela con tu DNI en el punto indicado.', solicitar: false, ayuda: false};
  if (propia) return {texto: 'Tu tarjeta de reemplazo ya fue entregada.', solicitar: false, ayuda: false};
  if (tarjeta && solicitudes.some(s => s.tarjeta_nueva_id === tarjeta.id && s.estado === 'entregada') && !bloqueada)
    return {texto: 'Esta es tu tarjeta de reemplazo: ya la recibiste.', solicitar: false, ayuda: false};
  if (bloqueada) return {texto: 'Aún no has pedido una reposición.', solicitar: true, ayuda: true};
  return {texto: 'Disponible después de bloquear la tarjeta.', solicitar: false, ayuda: false};
}
