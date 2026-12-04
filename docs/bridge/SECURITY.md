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
  volta para antes da última hora confiável gravada, e a hora do telefone não é gravada.
- Hora confiável, para a ponte, é a que o Meshtastic recebeu do aplicativo conectado ao rádio (a
  hora ou a posição do celular), de NTP por Wi-Fi ou Ethernet, do GPS, ou a de um relógio RTC lido
  na partida. A hora que vem de outros nós da malha e a dos telefones Bitchat não contam. A ponte
  grava a marca com a primeira hora confiável depois de ligar e depois a cada hora; uma hora
  confiável menor que a marca a substitui logo, sem esperar a próxima gravação (a que continua
  recuando é gravada no máximo a cada dez minutos, e também antes de um sono profundo ou de um
  reinício que avisa os módulos; um que não avisa, como o reinício do servidor web, o da atualização
  DFU no nRF52 ou o de uma falha, e, nos ESP32, o sono profundo com hora para acordar das funções
  ROUTER e ROUTER_LATE, inclusive o de bateria fraca, deixa a marca anterior). A marca vai no máximo até dez anos depois da compilação.
- Esse teto não protege de toda data errada. Um GPS adiantado em menos de dez anos vira a marca e,
  depois de um corte de energia sem fonte confiável, a ponte fica em `Clock not set` e recusa os
  telefones com a hora certa. Para corrigir, basta conectar o aplicativo Meshtastic uma vez (ele
  manda a hora) ou ter NTP ou GPS com a hora certa: a ponte passa a usar essa hora e a grava como
  marca em seguida. Se o próprio GPS estiver errado, é preciso desligá-lo antes, porque o Meshtastic
  prefere a hora do GPS à do aplicativo.
- O cache de frames vistos guarda 512 IDs por 250 s e, cheio, cede o mais antigo. Uma conexão só, no
  limite da cota dela, o enche em cerca de 100 s, e um frame capturado ainda dentro da janela de
  ±120 s pode então voltar. O efeito: a ponte o repassa de novo pelo Bluetooth (os telefones
  descartam a cópia que já viram); um comando pode ser respondido outra vez (as respostas têm
  intervalo: 5 s, o socorro 5 min, o recado 10 min); um anúncio repetido renova a presença do
  telefone e pode levar o link dele para o de quem repete, até o próximo anúncio do telefone (nesse
  tempo, o telefone não escreve ao LoRa e recebe `Conecte o Bitchat direto…`). O
  diário em NVS continua impedindo segunda exportação ao LoRa, segundo envio pelo túnel e segundo
  transporte de pagamento. Recusar frames novos com o cache cheio pararia a ponte; por isso esse
  limite fica.
- Com `@apelido`, a mensagem direta de um nó favorito vai ao telefone com esse apelido entre os que
  já se anunciaram no Bluetooth deste rádio, direto ou repassados por outro telefone (não pelo
  túnel). O apelido não é verificado: qualquer aparelho que se anuncie aqui escolhe o seu, e pode
  escolher o de outro. Com dois apelidos iguais, nenhum recebe sem o rótulo que traz o começo do ID.
  Um apelido que começa com o de outro telefone (`bia oi` diante de `bia`) não recebe a resposta
  feita ao outro quando o outro escreveu àquele nó nos últimos 30 minutos, ainda que ele também
  tenha escrito. Quem escreveu guarda nesse tempo o lugar na tabela, para que ninguém o empurre para
  fora e tome o apelido dele, e o próprio ID: nenhum aparelho o anuncia com outra chave e outro nome
  para deixar sozinho um impostor com o apelido dele. Em regra, essas chaves são as do próprio
  telefone: só escreve ao LoRa o telefone conectado direto à ponte cujo último anúncio direto (TTL 7)
  chegou pela mesma conexão da conversa privada, depois de ela abrir. A conversa prova o ID, não a
  chave de assinatura nem o apelido anunciados com ele; sem essa exigência, um aparelho que anunciasse antes o ID de um
  telefone, com chave e apelido seus, fazia a mensagem do telefone sair com o apelido do aparelho, e a
  conversa guardava as chaves do aparelho por 30 minutos, tirando do telefone o próprio ID. Um
  telefone que a ponte só ouve por meio de outro não escreve ao LoRa, salvo no limite abaixo. A
  confirmação mostra o apelido com que a mensagem saiu. A ponte guarda oito conversas,
  no máximo quatro de cada telefone, e nenhuma em curso cede o lugar (com as oito em curso, ou com
  quatro do próprio telefone, a mensagem a um nó novo espera). Passados os 30 minutos, outro
  aparelho com o mesmo apelido pode tomar o lugar. Limite conhecido: duas identidades, que podem
  estar num só aparelho conectado à ponte, ocupam as oito conversas com mensagens a quatro favoritos
  e fazem os outros esperarem enquanto continuarem escrevendo (cerca de uma mensagem a cada 3 a 4
  minutos basta) e até 30 minutos depois, negação de serviço que o orçamento comum das mensagens
  diretas (cinco e depois uma a cada 3 minutos) já permitia.
  Limite conhecido: o Bitchat assina o anúncio, mas não a contagem de saltos (TTL), e a ponte aceita
  mensagens privadas sem assinatura (o Bitchat do iPhone não as assina; a assinatura do Android pode
  ser retirada no caminho). Um aparelho conectado à ponte que anuncie primeiro o ID de um telefone,
  com chave e apelido próprios, e depois repasse os pacotes desse telefone com TTL 7, faz a mensagem
  dele ao LoRa sair com o apelido do aparelho. Para isso, precisa ficar no caminho entre o telefone e
  a ponte; não lê a mensagem nem muda o texto. A resposta a `@apelido-do-aparelho`, o apelido que o
  nó vê no rótulo, e o `Responder` chegam ao telefone pelo aparelho, que não as lê, mas pode
  descartá-las; já a resposta ao apelido verdadeiro do telefone chega a quem anunciar esse apelido
  aqui, inclusive a outra identidade do próprio aparelho, porque o ID do telefone passa a levar o
  apelido do aparelho e o apelido verdadeiro fica sem dono. A conversa então prende o ID do telefone
  à chave do aparelho até 30 minutos depois da última mensagem. Nesse tempo, o telefone não escreve
  ao LoRa com o próprio apelido por esta ponte (pelo aparelho, a mensagem continua saindo com o
  apelido do aparelho, o que renova o prazo), os anúncios dele são recusados, o texto público dele
  não passa por ela e, se for Android, a conversa privada dele com a ponte fica muda (a ponte recusa
  os pacotes que ele assina com a própria chave). A confirmação
  (`Enviado a <nome> pelo LoRa como [Bitchat <apelido>].`) mostra o apelido usado, para que o
  telefone perceba e peça ao nó a resposta pelo apelido do rótulo; se o aparelho usar o mesmo
  apelido do telefone, a confirmação parece normal, mas o prazo vale do mesmo jeito. Mesmo sem isso,
  um aparelho que ocupa primeiro o ID de um telefone e continua a anunciá-lo diretamente deixa o
  telefone sem escrever ao LoRa enquanto anunciar e até 3 minutos depois (e até o anúncio seguinte
  do telefone), e o aviso pede ao telefone, já conectado, que conecte direto. A correção exige que o
  próprio Bitchat ligue o apelido à conversa privada.
  O rótulo com o começo do ID tem só dois bytes: quem achar um ID que comece igual (o que qualquer um
  consegue) e se anunciar com o mesmo apelido deixa os dois sem a mensagem pelo rótulo.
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

| Ameaça                                      | Defesa implementada                                                                                                                                                                                 | Teste que pode refutar / lacuna                                                                                                   |
| ------------------------------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | --------------------------------------------------------------------------------------------------------------------------------- |
| Frame malformado ou enorme                  | Limites antes de cópia, buffers limitados, validação de comprimentos e UTF-8                                                                                                                        | ASan/UBSan, mutações estruturadas e entradas aleatórias; callbacks BLE ainda precisam de bancada                                  |
| Fragmentos consomem toda a RAM              | 3 remontagens BLE e 3 de túnel, teto por frame e prazo não renovável                                                                                                                                | Ocupar todas, repetir fragmento, aguardar prazo, verificar liberação e heap em rádio                                              |
| Spoof ou assinatura maleável                | Ed25519 da biblioteca upstream, S canônico, pontos inválidos/pequena ordem recusados                                                                                                                | Vetores independentes do cliente; não substitui auditoria criptográfica externa                                                   |
| Replay e reordenação                        | Frescor ±120 s, ID SHA-256 canônico sem TTL, cache de 512 IDs por 250 s (mais que o dobro da janela)                                                                                                | Repetir antes/depois do prazo, voltar relógio e reiniciar; cheio, o cache cede o mais antigo                                      |
| Reinício de gateway                         | Diário de 64 IDs/10 min em NVS, gravação antes de exportação                                                                                                                                        | Corte no ponto de gravação; erro NVS bloqueia; cheio, o ID mais antigo cede lugar                                                 |
| Eco entre A/B/C                             | IDs canônicos, texto de outra ponte e texto `[MT ` nunca exportados, C não reexporta                                                                                                                | Duas pontes, redes sobrepostas e B+C; não existe garantia de entrega exatamente uma vez                                           |
| Duas pontes B sobrepostas                   | Prova autenticada na presença; a de maior número de nó espera e retoma sozinha                                                                                                                      | Uma ponte invisível à outra pode escapar e duplicar texto; prova forjável na chave pública                                        |
| Inundação e Sybil                           | Cotas por conexão e por remetente antes do cache, que cede o mais antigo; até 2 identidades diretas por conexão e 4 por número de conexão em 3 min (a mais nova de uma conexão anterior cede o lugar e guarda as chaves por 3 min enquanto continuar na tabela), à frente das repassadas; fila LoRa 8; orçamento | Um atacante com muitas conexões ocupa até 2 vagas por conexão; DoS permanece possível                                             |
| Respostas de pagamento                      | Uma resposta por pagamento (número e mensagem sem TTL) em 250 s; todas num orçamento (3 seguidas, depois 1 por minuto); recusa só direta, a nó de chave conhecida; atraso pede token assinado       | Partes inválidas ou pagamentos autoassinados contínuos no canal; partes avulsas geram até 2 pedidos cada, no tempo de ar da ponte |
| Aplicativo Meshtastic sem lugar             | Um link guardado para o app contra telefones Bitchat (2 no ESP32, 1 no nRF52); só vínculo pareado com PIN conta como do dono; cheio, anúncio original                                               | Aparelho que conecta e nunca entra no Bitchat ocupa o link; três telefones Bitchat e o app                                        |
| Mensagem de favorito ao dono lida por outro | Sem `@apelido`, só a resposta (`reply_id`) às duas últimas mensagens do telefone                                                                                                                    | Quem escreve `@apelido` escolhe a quem vai; o apelido não é verificado (ver acima)                                                |
| Tempo de ar fora do orçamento               | `want_ack` só com vizinho direto que repete, ouvido nas últimas 2 h                                                                                                                                 | Com vizinho, colisões ainda custam repetições não contadas                                                                        |
| Um iPhone lento bloqueia outros             | Fila de saída separada por conexão, rodízio e prazo                                                                                                                                                 | Medir justiça com 3 clientes, um sem consumir; timeout descarta conexão para ressincronizar                                       |
| Mudança de canal/PSK                        | Vínculo de configuração por digest, validação repetida                                                                                                                                              | Mudar índice, nome, PSK, MQTT ou papel com filas cheias: deve bloquear                                                            |
| Queda de tensão, firmware incorreto         | Sem erase/bootloader/partições no pacote, preflight e confirmação física                                                                                                                            | Nenhuma gravação é livre de risco; recuperação e preservação ainda não testadas                                                   |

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
