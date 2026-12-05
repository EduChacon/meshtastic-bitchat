# Conversa privada com a ponte e mensagens privadas pelo LoRa (experimental, a partir da `1.0.0-beta.17`)

**Nada disso foi ligado em aparelho.** O protocolo foi conferido byte a byte com uma implementação
independente do Noise e com o código do Bitchat para iPhone e Android, e o fluxo completo passou nos
testes em computador, com telefones e rádio simulados. A conversa com o aplicativo de verdade ainda não
foi ensaiada.

## Conversa privada com a ponte

No Bitchat, a ponte aparece na lista de pessoas com o nome que ela anuncia. Tocando nela, abre-se uma
conversa privada, como com qualquer pessoa, e os pedidos feitos ali têm resposta só ali, sem aparecer
no chat público.

a) **Basta a palavra:** `bateria`, `quem`, `guia`, `teste`, `recado <texto>`, `sos <texto>`, ou `ponte`
para o estado (em inglês, `battery`, `who`, `guide`, `test`, `note`, `sos`, `bridge`). Os comandos
completos (`!ponte bateria`) também valem. `ajuda` (ou `help`) e qualquer outra coisa recebem a lista
de palavras. A resposta sai na língua da palavra; as palavras iguais nas duas línguas (`sos`, `radios`,
`status`) seguem a língua usada antes na conversa.

b) **As regras são as do chat público:** a lista de rádios continua só no aplicativo do próprio rádio,
o recado só muda por quem está ligado diretamente ao rádio, e os ajustes continuam só pelo aplicativo
Meshtastic. O que um pedido manda ao LoRa (um socorro, um teste de alcance) vai ao LoRa como no chat
público; o resultado de um teste de alcance pedido na conversa privada volta a ela.

c) **Criptografia:** a mesma das conversas privadas entre telefones (protocolo Noise, com a chave que a
ponte anuncia). Cada mensagem recebida é confirmada como entregue. A ponte mantém até três conversas ao
mesmo tempo; uma conversa aberta e usada nos últimos dois minutos não dá lugar a outra, e uma conversa
parada por 30 minutos é encerrada. Depois de reiniciar o rádio, a primeira mensagem refaz a conversa
sozinha.

d) **Proteções:** os pacotes de abertura da conversa não são assinados, então qualquer um poderia se
passar por um telefone. Por isso:
   - nada que não se autentique encerra uma conversa ou uma abertura em curso;
   - a ligação Bluetooth pela qual a ponte responde a um telefone só muda com um pacote que se autentica
     (a última etapa da abertura ou uma mensagem que se decifra); um pacote qualquer com o ID de outro
     telefone não desvia as respostas dele;
   - um telefone novo só ocupa um lugar com um pacote de abertura bem formado, e no máximo seis seguidos e
     depois um a cada 5 s para todos; lugares de conversas ainda não abertas cedem primeiro, e nunca tomam
     o de uma conversa aberta e em uso;
   - as aberturas são limitadas por telefone e no total, e as respostas a dez de uma vez e uma por segundo
     depois.

e) **O túnel de laboratório não leva estas conversas:** pacotes endereçados à própria ponte nunca são
repassados nem postos no túnel.

f) **Android com o T1000-E:** o Bitchat do Android não junta uma resposta que o rádio manda em
pedaços, e o T1000-E manda em pedaços toda resposta com mais de cerca de 165 bytes de texto, como a
lista de palavras. Com um telefone Android, essas respostas não chegam; com o iPhone, ou numa ponte
ESP32, chegam. Concluído pela leitura do código, não verificado em aparelho
([compatibilidade](COMPATIBILITY.md#versões-novas-do-bitchat)).

## Mensagens privadas pelo LoRa

Na conversa privada com a ponte:

a) **Só aos favoritos do rádio.** `@nome texto` (ou `@nome: texto`) manda `texto` como mensagem direta
ao nó Meshtastic com esse nome, desde que o dono o tenha marcado como favorito no aplicativo Meshtastic
do rádio da ponte: o nome longo ou o curto, sem diferença entre maiúsculas e minúsculas, o mais longo que
coincidir. No LoRa a mensagem sai como `[Bitchat apelido] texto`, com até 200 bytes no total, sempre
cifrada com as chaves dos dois rádios (PKI). Pede confirmação, e o rádio a repete até ouvi-la, só
quando um vizinho direto que repete foi ouvido nas últimas 2 horas; sozinho, o rádio a mandaria três
vezes, fora da conta de tempo de ar da ponte. No modo econômico, nunca pede.
Quebras de linha e caracteres de controle viram espaços. A ponte responde `Enviado a <nome> pelo LoRa
como [Bitchat <apelido>].`, com o apelido com que a mensagem saiu, quando entrega a mensagem ao firmware
para envio; isso não confirma a chegada ao nó.

b) **Recusas,** sem nada no ar, em português e em inglês:
   - qualquer nome que não seja de um favorito, conhecido ou não, recebe a mesma resposta
     (`Não é possível mandar a "<nome>": só aos favoritos do rádio.`), para que a conversa não revele
     quais nós o rádio conhece;
   - dois favoritos com o mesmo nome;
   - favorito ainda sem chave pública (o firmware não manda mensagem direta sem ela);
   - texto vazio ou longo demais;
   - rádio em modo radioamador (nada vai cifrado nesse modo);
   - telefone que não está conectado direto à ponte, ou cujo último anúncio direto (o que chega sem
     passar por outro aparelho) não chegou pela mesma conexão da conversa privada, depois de ela abrir
     (`Conecte o Bitchat direto a esta ponte e tente de novo em instantes.`): a conversa privada prova o
     ID do telefone, mas não a chave de assinatura nem o apelido anunciados com ele, que qualquer
     aparelho anuncia, e a mensagem sai com esse apelido. Um telefone que a ponte só ouve por meio de
     outro não manda mensagem ao LoRa. A ponte só sabe que um pacote veio direto pela contagem de
     saltos, que o Bitchat não assina (limite em [segurança](SECURITY.md)). Um telefone conectado direto
     também recebe esse aviso logo depois de reconectar, até o anúncio seguinte (o Bitchat anuncia a
     cada 15 a 40 s); quando uma cópia repassada de uma mensagem dele chega antes da original (só essa
     mensagem é recusada); quando outro aparelho conectado entrega antes uma cópia de um anúncio dele
     com TTL 7, até o anúncio seguinte do telefone; e enquanto outro aparelho ocupa o ID dele, até 3
     minutos depois do último anúncio direto desse aparelho ou, no limite conhecido, até 30 minutos
     depois da última mensagem, ainda que o aparelho já tenha saído, e até o anúncio seguinte do
     telefone;
   - LoRa ocupado ou sem folga de tempo de ar;
   - limite: duas mensagens de cada telefone e depois uma a cada 20 s; para todos os telefones juntos,
     cinco e depois uma a cada 3 minutos;
   - mensagem a um nó com que o telefone ainda não tem conversa em curso, quando as oito conversas
     estão em curso ou quando o telefone já tem quatro (ver abaixo)
     (`Aguarde: conversas pelo LoRa demais em aberto.`).

c) **A resposta volta ao telefone** só quando vem de um favorito, cifrada para este rádio (PKI), e não é
uma reação ("tapback"). Vai à conversa privada como `[MT nome] texto` (`nome#xxxx` quando dois nós têm
o mesmo nome) em dois casos:
   - começa com `@apelido` de um telefone que se apresentou a este rádio pelo Bluetooth (não um telefone
     conhecido pelo túnel nem outra ponte); se dois telefones usam o mesmo apelido, só vale a forma com o
     começo do ID, `@apelido#xxxx`, como aparece no chat; com dois iguais e sem ela, a mensagem não vai a
     nenhum. Quando mais de um apelido cabe no começo do texto (`@bia oi tudo bem` serve a `bia` e a
     `bia oi`), vale o mais longo, salvo se um telefone de apelido mais curto escreveu àquele nó nos
     últimos 30 minutos, mesmo que o de apelido mais longo também tenha escrito: aí a mensagem não vai a
     nenhum pelo apelido, para que um telefone chamado `bia oi` não leia a resposta feita para `bia`
     (valem a forma com o começo do ID e a resposta do caso abaixo, a uma mensagem de um telefone cujo
     apelido cabe no texto). A ponte compara só os telefones da tabela dela: quem escreveu a um nó guarda,
     enquanto durar essa conversa (30 minutos), o lugar na tabela, mesmo calado, e o próprio ID (com a
     chave e o apelido anunciados pela conexão da conversa, que são os dele, salvo no limite descrito em
     [segurança](SECURITY.md)), que nenhum aparelho anuncia com outra chave nesse tempo. A ponte guarda
     até oito conversas, no máximo quatro de cada telefone, e nenhuma em curso cede o lugar: com as oito
     em curso, ou com quatro do próprio telefone, a mensagem a um nó novo espera. Depois dos 30 minutos, outro telefone com o mesmo apelido pode tomar o lugar;
   - sem `@`, responde (`Responder` no aplicativo Meshtastic, que leva o número da mensagem
     respondida) a uma das duas últimas mensagens que o telefone mandou àquele nó, nos últimos 30
     minutos. Cada telefone tem a sua conversa com o nó: a resposta a uma mensagem de quem escreveu
     antes volta a ele, e não ao último telefone que escreveu. O que o nó escreve sem responder, mesmo logo
     depois, também é do dono, para que quem escreve a um favorito não leia o que ele manda ao dono.

   A mesma mensagem repetida pelo nó em até 2 minutos passa uma vez só. Todas as outras mensagens diretas
   são do dono do rádio e só aparecem no aplicativo Meshtastic, como sempre.

d) **O dono vê tudo:** o aplicativo Meshtastic do rádio da ponte continua mostrando todas as mensagens
diretas que o rádio recebe, inclusive as levadas a telefones; as que os telefones mandam saem do rádio
dele, com o nó dele como remetente.

e) **Telefone longe:** a mensagem fica guardada até o telefone confirmar que a recebeu, por no máximo 24
horas: três por telefone, três de cada nó, oito ao todo; a mais antiga dá lugar à nova. Ela só é enviada
a um telefone presente (conversa com sinal de vida nos últimos 30 s, ou apresentação ao rádio nos últimos
30 s); sem a confirmação, vai de novo, com o mesmo identificador, depois de 30 s, e o aplicativo não a
mostra duas vezes. Quando o telefone se apresenta perto da ponte, mesmo de volta por outra ligação
Bluetooth, ela abre a conversa privada e entrega; um anúncio dele repassado por outro aparelho não
desvia a entrega.

f) **A ponte lê o texto:** ela abre a mensagem do Bitchat e a cifra de novo para o LoRa, e o contrário.
Não é cifragem de ponta a ponta entre o telefone e o nó. O nó vê que a mensagem veio do rádio da ponte.

g) **O dono decide:** no aplicativo Meshtastic do rádio da ponte, `!bridge dm off` (ou
`!ponte privado off`) desliga as mensagens privadas pelo LoRa, nos dois sentidos, e apaga na hora as
mensagens guardadas e a lembrança das conversas; `!bridge dm on` religa. Vem ligado. A escolha fica
gravada (no nRF52, num arquivo próprio, que não altera os arquivos das versões anteriores); se o valor
gravado não puder ser lido, as mensagens ficam desligadas.

## Para quem desenvolve

- `src/bridge/BridgeNoise.*`: Noise XX e o enquadramento do Bitchat; os mesmos arquivos da ponte MeshCore.
- `src/bridge/BridgePrivate.*`: sessões, aberturas, respostas, `@nome` e caixa de entrada.
- `src/bridge/nrf52/BridgeNrf52Prefs.cpp`: a gravação do nRF52, com `dm` em `/prefs/bitchat_dm.dat`.
- Testes: `tools/bridge/test_host.py` (vetores de `tools/bridge/noise_vectors.py`),
  `tools/bridge/test_flow.py` (as conversas e as mensagens pelo LoRa, com telefones e rádio simulados),
  `tools/bridge/test_ble.py` (a gravação do nRF52) e `tools/bridge/test_defaults.py` (a leitura de `dm`
  ao ligar).
