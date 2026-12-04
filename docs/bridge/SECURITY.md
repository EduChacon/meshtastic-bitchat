# Segurança e limites de confiança

Esta é uma versão beta sem ensaio em aparelho, não uma auditoria independente nem uma garantia de
ausência de vulnerabilidades. BLE e texto público dedicado começam ativos nesta revisão;
ver [padrões, chave pública e migração](DEFAULTS.md). Não há atualização
própria, telemetria externa da ponte ou execução de comandos recebidos por mensagem.

## Fronteiras

- A encaminha pacotes Bitchat com autenticação/frescor verificáveis e formatos limitados.
  As sessões Noise permanecem nos clientes. A ponte não termina sessões nem guarda chaves
  privadas de clientes. Sua identidade própria serve para presença e texto traduzido.
- B exporta **texto público** autorizado para um canal secundário e vice-versa. A PSK protege
  o transporte Meshtastic somente quando a chave é secreta; não protege a cópia pública no
  Bitchat. O canal automático `Bitchat` usa uma chave publicada e não oferece privacidade.
  Exportar outro canal exige confirmação local. Canal primário, PSK curta/default stock,
  chave fora do tamanho aceito e MQTT são recusados.
- C acrescenta HMAC e domínio ao transporte de bytes. O HMAC autentica membros do domínio,
  não uma pessoa. Não substitui Noise/Ed25519. O modo privado é experimental e separado:
  conteúdo cifrado pode ser mídia; o gateway não consegue distingui-lo de texto.
- PeerID e assinatura da presença constituem uma associação TOFU em RAM. Uma presença
  autoassinada não prova posse da chave privada Noise anunciada. Verificação de contatos
  continua sendo responsabilidade dos apps e dos usuários. Apelidos não autenticam origem.
- Um participante que conhece a PSK pode produzir envelopes e marcadores válidos. Não
  tratamos usuários autorizados à chave como autoridades administrativas. NodeNum também
  não é identidade pessoal autenticada entre redes.
- Na chave pública automática, qualquer pessoa pode produzir provas de conflito e pôr uma
  ponte em espera enquanto as repetir. As provas coordenam pontes cooperativas; não autenticam
  participantes como confiáveis. DoS ou supressão por participante malicioso permanecem possíveis.
- Qualquer peer pode se declarar ponte no próprio anúncio (TLV `0x7f`). Com `!bridge link on` (o
  padrão), o texto `[MC nome] …` dele sai no LoRa como `MC nome (apelido): …`: o nome entre colchetes
  não é verificado, mas o apelido de quem o postou vai junto.
- Sem hora confiável, a hora vem dos telefones Bitchat que se anunciam direto ao rádio, um voto
  por conexão Bluetooth. Quem abrir mais conexões que os telefones presentes ainda pode adiantar
  esse relógio enquanto estiver perto e fazer a ponte recusar as mensagens dos demais. A hora não
  volta para antes da última hora confiável gravada, e a hora do telefone não é gravada. Essa marca
  só muda com hora confiável (uma menor a abaixa) e vai no máximo até dez anos depois da
  compilação, para que um GPS com a data errada não impeça os telefones de acertar a hora depois.
- **Sem PIN (`No PIN`).** Nesse modo o serviço Meshtastic do rádio não exige criptografia nem
  autenticação: qualquer aparelho ao alcance que conecte pode ler e escrever nele, o que dá
  administração local completa (canais, chaves, ajustes). O firmware original deixa de anunciar
  quando o aplicativo conecta; a ponte continua anunciando para os telefones Bitchat, então outro
  aparelho pode fazer isso ao mesmo tempo que o dono. Com a ponte, manter um PIN (`Random PIN` ou
  `Fixed PIN`).
- Com `LoRa: all messages`, o texto público de qualquer pessoa no `#mesh` ao alcance da ponte
  é publicado no canal LoRa, mesmo sem ela saber da ponte. A assinatura
  Bitchat ainda é verificada; apelidos e texto de entrada nunca executam administração.

## Ameaças, defesa e como refutar

| Ameaça                                      | Defesa implementada                                                                                                                                              | Teste que pode refutar / lacuna                                                                  |
| ------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------ |
| Frame malformado ou enorme                  | Limites antes de cópia, buffers limitados, validação de comprimentos e UTF-8                                                                                     | ASan/UBSan, mutações estruturadas e entradas aleatórias; callbacks BLE ainda precisam de bancada |
| Fragmentos consomem toda a RAM              | 3 remontagens BLE e 3 de túnel, teto por frame e prazo não renovável                                                                                             | Ocupar todas, repetir fragmento, aguardar prazo, verificar liberação e heap em rádio             |
| Spoof ou assinatura maleável                | Ed25519 da biblioteca upstream, S canônico, pontos inválidos/pequena ordem recusados                                                                             | Vetores independentes do cliente; não substitui auditoria criptográfica externa                  |
| Replay e reordenação                        | Frescor ±120 s, ID SHA-256 canônico sem TTL, cache de 512 IDs por 250 s (mais que o dobro da janela)                                                             | Repetir antes/depois do prazo, voltar relógio e reiniciar                                        |
| Reinício de gateway                         | Diário de 64 IDs/10 min em NVS, gravação antes de exportação                                                                                                     | Corte no ponto de gravação; erro NVS bloqueia; cheio, o ID mais antigo cede lugar                |
| Eco entre A/B/C                             | IDs canônicos, texto de outra ponte e texto `[MT ` nunca exportados, C não reexporta                                                                             | Duas pontes, redes sobrepostas e B+C; não existe garantia de entrega exatamente uma vez          |
| Duas pontes B sobrepostas                   | Prova autenticada na presença; a de maior número de nó espera e retoma sozinha                                                                                   | Uma ponte invisível à outra pode escapar e duplicar texto; prova forjável na chave pública       |
| Inundação e Sybil                           | Cotas por conexão e por remetente antes do cache, que cede o mais antigo; até 2 identidades diretas por conexão, à frente das repassadas; fila LoRa 8; orçamento | Um atacante com muitas conexões ocupa até 2 vagas por conexão; DoS permanece possível            |
| Partes de pagamento sem valor               | Recusa só direta, a nó de chave conhecida, uma por minuto; no máximo duas respostas à frente do texto                                                            | Partes inválidas contínuas no canal; medir o tempo de ar                                         |
| Aplicativo Meshtastic sem lugar             | Um link Bluetooth sempre livre para o app (Bitchat: 2 no ESP32, 1 no nRF52); cheio, anúncio original                                                             | Três telefones Bitchat e o app em aparelho                                                       |
| Mensagem de favorito ao dono lida por outro | Sem `@apelido`, só a resposta (`reply_id`) às duas últimas mensagens do telefone                                                                                 | O nó que escreve `@apelido` de outro telefone escolhe a quem vai                                 |
| Tempo de ar fora do orçamento               | `want_ack` só com vizinho direto que repete, ouvido nas últimas 2 h                                                                                              | Com vizinho, colisões ainda custam repetições não contadas                                       |
| Um iPhone lento bloqueia outros             | Fila de saída separada por conexão, rodízio e prazo                                                                                                              | Medir justiça com 3 clientes, um sem consumir; timeout descarta conexão para ressincronizar      |
| Mudança de canal/PSK                        | Vínculo de configuração por digest, validação repetida                                                                                                           | Mudar índice, nome, PSK, MQTT ou papel com filas cheias: deve bloquear                           |
| Queda de tensão, firmware incorreto         | Sem erase/bootloader/partições no pacote, preflight e confirmação física                                                                                         | Nenhuma gravação é livre de risco; recuperação e preservação ainda não testadas                  |

O diário guarda IDs e horários, sem corpo de mensagem. Cada atualização grava somente um
registro de 24 bytes em uma chave NVS própria, não toda a tabela; o desgaste real depende
do gerenciamento NVS e da flash e ainda precisa ser medido. O túnel verifica espaço antes
de persistir. Presenças C usam dedup em RAM para não
consumir o diário de mensagens. IDs truncados do diário/envelope têm 128 bits; colisão é
extremamente improvável, não impossível. Colisões e saturação causam descarte, nunca
substituição silenciosa de identidade ou abertura de canal.

## Privacidade e armazenamento

O código da ponte não registra corpos, localização ou chaves. A variante usa `DEBUG_MUTE`.
**O firmware Meshtastic mantém seu armazenamento nativo**, inclusive histórico de texto
quando habilitado e configurações com PSK. Isso não é eliminado pela ponte. Backups, dumps
de flash e NVS contêm material sensível: manter privados, nunca anexar a issues/releases.
RAM temporária contém pacotes cifrados e texto público durante o processamento.

Não há criptografia de flash ou secure boot novos, e não se alteram eFuses. Quem obtiver
acesso físico pode ler a identidade da ponte e as PSKs conforme a proteção stock do aparelho.
Perda da ponte exige avaliar revogação/troca das chaves do domínio e dos canais afetados.
Não prometer sigilo futuro por apenas apagar uma entrada de menu.

## Criptografia e dependências

Ed25519, SHA-256, HMAC e HKDF usam Crypto 0.4.0, a biblioteca já utilizada pelo firmware.
O projeto não cria algoritmo criptográfico. A verificação adicional recusa encodings não
canônicos antes de chamar a biblioteca; os valores de pequena ordem têm proveniência
libsodium, com licença preservada. O envelope e os domínios de HKDF estão versionados.

As versões vêm do commit upstream fixado. A release registra os conteúdos das dependências
e seus SHA-256; isso detecta deriva, não comprova ausência de CVEs. Bibliotecas, SDK e
toolchain precisam continuar recebendo revisão de segurança antes de promover uma versão
de bancada a uso cotidiano. Nenhum binário de ponte de terceiros foi usado.

## Comportamento fechado e recuperação

Relógio ausente (até um telefone ou fonte confiável fornecer a hora), configuração inválida,
versão de envelope desconhecida, HMAC inválido, fila cheia ou armazenamento falho resultam em
descarte/bloqueio com contador. Não há
fallback para Nostr, MQTT ou texto claro. Abrir Bitchat perto da ponte e usar o menu de
estado/alternância é a recuperação normal prevista. Reboot esvazia peers e filas voláteis;
não resolve armazenamento corrompido e não autoriza apagar NVS.

Não executar ensaios ativos contra redes de terceiros. Usar mensagens, identidades e PSKs
sintéticas em rede consentida, antena correta e controles RF originais.
