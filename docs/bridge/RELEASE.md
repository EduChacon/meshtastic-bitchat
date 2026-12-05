# Meshtastic ↔ Bitchat 1.0.0-beta.20

**Versão beta, com um aparelho relatado em funcionamento na versão anterior.** Em um Heltec V3
com Bitchat iOS 1.8.0, a `1.0.0-beta.4` teve o telefone reconhecido (`Phones 1/1`, `People 2`)
e texto nos dois sentidos (`LoRa out 2 in 1`); o relatório `!bridge` dessa sessão mostrou o
caminho novo em uso: `path 9`, `in 230 out 59`, `wr 0`. É uma sessão em um aparelho, sem ensaio
de duração. **As mudanças da `1.0.0-beta.5` à `1.0.0-beta.20` foram simuladas e compiladas, sem ensaio
em aparelho.** Os outros nove alvos foram apenas compilados. Fazer backup privado antes de
instalar. Não há garantia de risco zero.

**O que a `1.0.0-beta.20` muda em relação à `1.0.0-beta.19`:** correções de uma revisão geral de
segurança e de funcionamento, e a conferência com as versões novas do Bitchat.

- **Texto público do Android chega ao LoRa:** o Bitchat do Android escreve o texto público para o
  endereço de todos (`FF FF FF FF FF FF FF FF`), e o do iPhone o deixa sem destinatário; a ponte só
  reconhecia o segundo e tratava o primeiro como mensagem a uma pessoa. Assim, o texto público, os
  comandos `!bridge`, o histórico, o túnel e os pagamentos Cashu que partiam de um Android não
  passavam pela ponte. Agora os dois valem como públicos.
- **Versões novas do Bitchat:** a ponte foi conferida com o Bitchat 2.1.3 para iPhone e 2.2.0 para
  Android pela leitura do código dos dois aplicativos e com mensagens montadas como eles as montam,
  **não em aparelho**. Limites achados (detalhes na
  [compatibilidade](https://github.com/EduChacon/meshtastic-bitchat/blob/v1.0.0-beta.20/docs/bridge/COMPATIBILITY.md#versões-novas-do-bitchat)):
  - **Filtro de spam** (iPhone 2.1.1 ou posterior, Android 2.1.0 ou posterior): o aplicativo
    oculta, sem avisar, parte do texto que vem do LoRa quando o canal está movimentado ou quando a
    ponte entrega o histórico. Para ver tudo, desligar o "filtro de spam" na tela de informações do
    aplicativo.
  - **Android com T1000-E:** respostas privadas da ponte com mais de cerca de 165 bytes de texto
    (a lista de palavras, por exemplo) não chegam ao celular.
  - **iPhone 2.0.0 e 2.1.0:** parte das mensagens desses celulares falha na conferência da
    assinatura; convém atualizar o aplicativo.
  - **iPhone 2.0.0 ou posterior:** uma mensagem privada a outro celular pode aparecer como "Levada por
    um amigo que talvez encontre o destinatário" sem que a ponte a leve.
- **Cache cheio:** o cache de frames vistos recusava entradas novas quando cheio, e uma inscrição
  Bluetooth ligada e desligada em laço, ou cerca de dois frames sem assinatura por segundo, paravam
  o relé, a exportação, a importação e as conversas privadas. Agora o mais antigo cede lugar (512
  entradas), os frames da própria ponte ficam fora, cada conexão e cada remetente têm uma cota antes
  de entrar, e a ponte assina o próprio anúncio no máximo a cada 5 s. Um frame fica lembrado por
  250 s, mais que a janela de ±120 s, para que um frame datado à frente não volte depois. Limite
  conhecido: uma conexão só, no máximo da cota, enche o cache em cerca de 100 s, e um frame capturado
  ainda dentro da janela pode voltar; o diário em NVS segue impedindo segunda exportação ao LoRa
  (efeitos na [segurança](https://github.com/EduChacon/meshtastic-bitchat/blob/v1.0.0-beta.20/docs/bridge/SECURITY.md)).
- **Cota de quem não assina:** um frame sem assinatura que só dá o ID de um telefone gasta a cota
  desse telefone na conexão pela qual chega. Quem o nomeia de outra conexão não gasta a cota da
  conexão do próprio telefone, e a mensagem privada verdadeira dele passa. O tráfego privado que
  segue pelo túnel usa uma cota da conexão pela qual chega, e não a que leva o texto do telefone ao
  LoRa.
- **Texto longo do Bitchat chega ao LoRa:** o aplicativo comprime o texto de 100 bytes ou mais, e a
  ponte o recusava em silêncio (contado como `pol`). Agora ela o lê descomprimido, inclusive
  comandos e prefixos, e o divide em até três partes; o que passar disso é contado como perdido.
- **Quebras de linha** viram espaços também no texto público, nos dois sentidos: ninguém forja outro
  apelido no LoRa nem uma linha `[bridge]` no Bitchat. Valem também U+0085, U+2028 e U+2029, que os
  aplicativos mostram como quebra, em tudo o que a ponte monta: texto, apelidos, nomes de nó, o
  nome de quem posta `[MC nome]`, o recado e o socorro.
- **Espera diante de outra ponte:** com as quebras trocadas por espaços, a ponte procura no LoRa o
  começo do primeiro texto de um telefone daqui já com essa troca, como a outra ponte o manda. Sem
  isso, um texto com quebra de linha nunca seria achado, e a ponte sairia da espera com a outra
  ativa. Uma ponte de versão anterior manda as quebras como estão; por isso a procura troca as
  quebras por espaços também no que ouve.
- **Ligação com o MeshCore:** qualquer telefone pode se declarar ponte, então o texto `[MC nome]`
  sai no LoRa como `MC nome (apelido): …`, com o apelido de quem o postou.
- **Telefones próximos e a tabela:** a nota da `1.0.0-beta.19` dizia que os telefones próximos
  sempre têm lugar na tabela, e não era verdade: um anúncio repassado por qualquer telefone também
  contava, e umas 24 identidades autoassinadas, repassadas a cada 3 minutos, tomavam todas as
  vagas. Agora só conta o anúncio que o telefone manda ele mesmo (TTL 7) pela própria conexão, cada
  conexão tem no máximo duas identidades assim, e as repassadas cedem a vaga primeiro. Quem abrir
  várias conexões ainda ocupa até duas vagas por conexão. Quem reconectar muitas vezes no mesmo
  número de conexão, com identidades novas a cada vez, fica com no máximo quatro como diretas em 3
  minutos, e um telefone que chega por outra conexão ainda encontra vaga. Chegando a quatro, cede o
  lugar a identidade mais nova de uma conexão anterior: o telefone que pega esse número depois não
  fica de fora por causa delas, e quem volta muitas vezes perde primeiro os próprios lugares. A
  identidade que cede guarda as chaves por 3 minutos, como antes, enquanto continuar na tabela (pode
  ser o telefone que acabou de sair): perde o lugar à frente das repassadas e, com a tabela cheia,
  pode sair dela antes. Um telefone que escreveu a um nó guarda,
  enquanto durar a conversa (30 minutos), o lugar na tabela, mesmo calado, e o próprio ID: nenhum
  aparelho o anuncia com outra chave nesse tempo.
- **Conexão reaberta:** o número de uma conexão Bluetooth volta a ser usado quando o telefone sai.
  Na conta das duas identidades só entram as anunciadas desde que a conexão atual abriu, para que as
  de quem a tinha antes não tirem do próximo telefone o lugar de direto (e um impostor com o ID dele
  não ganhe esse lugar).
- **Um link Bluetooth reservado ao aplicativo Meshtastic:** três telefones Bitchat ocupavam todas as
  conexões, e o dono não conectava o aplicativo (num rádio sem tela, nem mudava os ajustes). Agora
  os telefones Bitchat ficam com dois links no ESP32 e um no nRF52; com esses ocupados, o rádio
  anuncia como o firmware original, e um telefone Bitchat a mais que conecte mesmo assim é
  desligado, o mais novo primeiro. O limite da pilha Bluetooth não mudou.
- **Só o pareamento com PIN conta como do dono:** um telefone vinculado ao rádio com o PIN (no
  nRF52, nível de segurança 3 ou 4) não conta como telefone Bitchat; um vínculo sem PIN ("Just
  Works", que qualquer aparelho perto faz) conta. O link fica livre só de telefones Bitchat: um
  aparelho que conecta e nunca entra no Bitchat não é contado e ainda pode ocupá-lo.
- **Mensagens diretas:** depois de um `@Fav oi` de qualquer pessoa, toda mensagem do favorito sem
  `@` ia por 30 minutos ao telefone dela, inclusive as escritas ao dono. Agora, sem `@apelido`, só
  vai a resposta (`Responder` no aplicativo Meshtastic) a uma das duas últimas mensagens do
  telefone, nos 30 minutos seguintes. Uma mensagem guardada chega ao telefone que volta por outra
  conexão Bluetooth assim que ele se anuncia, sem esperar que escreva na conversa.
- **`@apelido` não é verificado:** com `@apelido`, a mensagem do favorito vai ao telefone com esse
  apelido entre os que já se anunciaram neste rádio. Qualquer aparelho que se anuncie escolhe o
  próprio apelido, e pode escolher o de outro; agora isso está na [segurança](https://github.com/EduChacon/meshtastic-bitchat/blob/v1.0.0-beta.20/docs/bridge/SECURITY.md). Com
  dois apelidos iguais, vale só a forma com o começo do ID (`@apelido#xxxx`). Quando mais de um
  apelido cabe no começo da mensagem, vale o mais longo, salvo se um telefone de apelido mais curto
  escreveu ao nó nos últimos 30 minutos, ainda que o de apelido mais longo também tenha escrito: um
  telefone chamado `bia oi` não lê a resposta feita a `bia`. Nesse caso valem o começo do ID e a
  resposta (`Responder`) a uma mensagem de um telefone cujo apelido cabe no texto. Cada telefone tem
  a sua conversa com o nó: a resposta a quem escreveu antes volta a ele, e não ao último telefone que
  escreveu.
- **Conversas em curso:** a ponte guarda até oito conversas com nós, e a mais antiga cedia o lugar à
  nova, mesmo em curso. Com mensagens a outros nós, outras identidades tiravam assim de quem escreveu
  a conversa, o lugar na tabela e o ID; com esse ID anunciado então com outro nome, outra identidade
  com o apelido de quem escreveu ficava sozinha com ele e recebia as respostas feitas a ele (as duas
  identidades podem estar num só aparelho). Agora nenhuma conversa em curso cede o lugar: cada
  telefone tem no máximo quatro, e com as oito em curso, ou com quatro do próprio telefone, a
  conversa com um nó novo espera (`Aguarde: conversas pelo LoRa demais em aberto.`).
- **Mensagem ao LoRa com o apelido de outro:** a conversa privada prova o ID do telefone, mas não a
  chave de assinatura nem o apelido anunciados com ele, que qualquer aparelho anuncia. Um aparelho
  que anunciasse antes o ID de um telefone, com chave e apelido seus, fazia a mensagem desse telefone
  a um nó sair com o apelido do aparelho (e a conversa do telefone passava a guardar as chaves dele).
  Agora só manda mensagem ao LoRa o telefone conectado direto à ponte, cujo último anúncio direto
  chegou pela mesma conexão da conversa privada, depois de ela abrir; os demais recebem `Conecte o
  Bitchat direto a esta ponte e tente de novo em instantes.` Um telefone que a ponte só ouve por meio
  de outro não manda mais mensagem ao LoRa, e a confirmação mostra o apelido com que a mensagem saiu
  (`Enviado a <nome> pelo LoRa como [Bitchat <apelido>].`). Limite conhecido: a ponte só sabe que um
  pacote veio direto pela contagem de saltos (TTL), que o Bitchat não assina; um aparelho conectado
  que fique no caminho de um telefone e repasse os pacotes dele com TTL 7 ainda faz a mensagem sair
  com o apelido do aparelho, pode receber a resposta escrita ao apelido verdadeiro do telefone, e o
  ID do telefone fica preso à chave do aparelho até 30 minutos depois da última mensagem
  ([segurança](https://github.com/EduChacon/meshtastic-bitchat/blob/v1.0.0-beta.20/docs/bridge/SECURITY.md)).
- **Português:** `!ponte` responde em português também a `on`, `off`, `local`, `lora`, `reset`, à
  recusa do canal público e ao estado, e `!ponte ajuda` lista os comandos. Na conversa privada, as
  palavras iguais nas duas línguas (`sos`, `radios`, `status`) seguem a língua usada antes.
- **Tempo de ar:** o rádio repetia até três vezes o texto que ninguém retransmitia (`want_ack`), e
  a conta de 10% da ponte só contava um envio. Agora a ponte só pede repetição quando um vizinho
  direto que repete foi ouvido nas últimas 2 horas. Partes de pagamento inválidas, que qualquer um
  no canal pode mandar, recebem no máximo uma recusa por minuto, só por mensagem direta a um nó de
  chave conhecida, e as respostas de pagamento passam à frente do texto no máximo duas seguidas.
  Um pagamento que chega tarde demais para os celulares só é anunciado a todos como atrasado quando
  as duas assinaturas do pagador conferem; sem elas, conta como parte inválida.
- **Respostas de pagamento:** um pagamento autoassinado ou repetido recebia resposta sem limite.
  Agora todas as respostas (entregue, sem telefones, atrasado, recusa) saem de um orçamento só:
  três seguidas, depois uma por minuto. O mesmo pagamento (número e mensagem, também repassado
  com outro TTL) ouvido de novo em 250 s não recebe outra resposta nem gasta o orçamento; a mesma
  mensagem com outro número é respondida à parte, para que uma cópia mandada antes com um número
  alheio não tome a resposta do pagamento verdadeiro. A recusa de partes quebradas de propósito em
  torno do número e da mensagem verdadeiros também fica à parte, e nenhuma recusa segue uma resposta
  já dada. Um pagamento atrasado passa pelas mesmas
  regras de token de um pagamento em tempo; sem token, ou com um que a ponte recusaria em tempo,
  recebe a recusa e não o aviso de atraso. Limite conhecido: partes avulsas fazem a ponte pedir as
  que faltam, até duas vezes por pagamento incompleto, dentro da conta de tempo de ar dela
  ([pagamentos](https://github.com/EduChacon/meshtastic-bitchat/blob/v1.0.0-beta.20/docs/bridge/CASHU.md)).
- **49,7 dias ligado:** depois que o `millis()` dá a volta, a espera da partida do LoRa, a recusa de
  provas de outra ponte e os intervalos do socorro, do recado e do teste de alcance não voltam. A
  lista de quem já recebeu o recado (12 h) e a de nomes ouvidos no LoRa (6 h) esquecem o que passou
  do prazo, para que um registro antigo não pareça recente de novo depois da volta. O mesmo vale
  para o ID guardado a um telefone ouvido direto (3 minutos): depois da volta, o de um telefone
  calado há muito não fica guardado como se ele estivesse perto.
- **Hora:** a marca da última hora confiável (aplicativo Meshtastic, NTP, GPS ou RTC) vai no máximo
  até dez anos depois da compilação, e uma hora confiável menor a substitui e é gravada logo, sem
  esperar a gravação de cada hora; uma hora que continua recuando é gravada no máximo uma vez a cada
  dez minutos (a marca na memória a acompanha na hora), para não gastar a memória flash, e também
  antes de um sono profundo ou de um reinício que avisa os módulos (o caminho comum do firmware). O
  que não avisa (por exemplo, o reinício pelo servidor web, pela atualização DFU no nRF52 ou por uma
  falha, e, nos ESP32, o sono profundo com hora para acordar das funções ROUTER e ROUTER_LATE,
  inclusive o de bateria fraca) não grava, e fica a marca anterior. No nRF52, a hora menor era gravada no máximo uma vez
  por dia, como as outras; agora segue a regra dos dez minutos. O teto não protege de um GPS adiantado em menos de dez anos: com
  essa marca e sem fonte confiável, a ponte fica sem hora e recusa os telefones. Para sair disso,
  basta conectar o aplicativo Meshtastic uma vez, ou ter NTP ou GPS com a hora certa; um GPS errado
  precisa ser desligado antes ([segurança](https://github.com/EduChacon/meshtastic-bitchat/blob/v1.0.0-beta.20/docs/bridge/SECURITY.md)).
- **Recado antigo:** um recado gravado por uma versão anterior com quebras de linha é limpo ao
  ligar, como um recado novo.
- **Sem PIN:** em `No PIN`, outro aparelho pode usar o serviço Meshtastic do rádio ao mesmo tempo que
  o dono, porque a ponte continua anunciando; agora está na [segurança](https://github.com/EduChacon/meshtastic-bitchat/blob/v1.0.0-beta.20/docs/bridge/SECURITY.md).
- **Só simulado e compilado:** 12042 verificações do fluxo completo.

**O que a `1.0.0-beta.19` muda em relação à `1.0.0-beta.18`:** correções de segurança de uma
revisão geral, as mesmas da ponte MeshCore `bitchat1.2`.

- **Bluetooth (ESP32):** um aparelho que pareia sem o PIN ("Just Works") é desconectado, o vínculo
  dele é apagado, e ele não toma o lugar do aplicativo Meshtastic nem recebe as notificações dele. No
  T1000-E experimental, o serviço do aplicativo segue a configuração de origem do Meshtastic.
- **Hora:** sem hora confiável, um voto por conexão Bluetooth; uma conexão só não leva mais a hora
  para longe da dos telefones (antes, um anúncio com data adiantada travava a ponte até reiniciar).
  Quem abrir mais conexões que os telefones presentes ainda consegue mudá-la enquanto estiver perto.
- **Espera diante de outra ponte:** num canal público qualquer um calcula a prova; a espera só se
  mantém se o texto de um telefone daqui aparecer no LoRa em até 60 s.
- **Identidade:** outro aparelho não toma o ID (e o nome) de um telefone presente; um aparelho que o
  tomou antes de o telefone chegar o perde 3 minutos depois de parar de se anunciar (antes, ficava
  com ele). Os telefones próximos sempre têm lugar na tabela, à frente dos conhecidos só pelo LoRa
  (não valia para identidades repassadas por outros telefones; corrigido na beta seguinte).
- **Diário de mensagens:** registros feitos com a hora adiantada, depois corrigida, deixam de valer.
- **Só simulado e compilado:** 2912 verificações do fluxo completo.

**O que a `1.0.0-beta.18` muda em relação à `1.0.0-beta.17`:** só o arquivo experimental do
T1000-E. Na ponte MeshCore, a conversa privada com um T1000-E não abriu em aparelho, e a causa vale
também aqui: o Bitchat para iPhone divide os pacotes privados (completados até 256 bytes) que não
cabem num envio em pedaços 1 byte maiores que o limite do Bluetooth, e esses pedaços nunca chegam.
O T1000-E aceitava 244 bytes por envio; agora aceita 257, e o pacote passa inteiro. Mensagens
privadas com mais de cerca de 150 caracteres continuam sem chegar ao T1000-E. Os aparelhos ESP32
não mudam. Compilado no GitHub; **não foi ligado em aparelho.**

**O que a `1.0.0-beta.17` mudou em relação à `1.0.0-beta.16`:** conversas privadas, experimentais.

- **Conversa privada com a ponte.** No Bitchat, a ponte aparece na lista de pessoas; numa conversa
  privada com ela basta a palavra (`bateria`, `quem`, `guia`, `teste`, `recado`, `sos`, ou `ponte` para
  o estado), e a resposta sai só ali. As regras são as do chat público. Criptografia Noise, a mesma das
  conversas entre telefones, conferida byte a byte com uma implementação independente.
- **Mensagens privadas pelo LoRa, só com os favoritos do rádio.** Na conversa com a ponte,
  `@nome texto` vai como mensagem direta cifrada (PKI) ao nó Meshtastic desse nome, como
  `[Bitchat apelido] texto`, desde que o dono o tenha marcado como favorito; qualquer outro nome recebe
  a mesma recusa, sem revelar quais nós o rádio conhece. A resposta do nó volta à conversa como
  `[MT nome] texto` quando começa com `@apelido` do telefone ou chega nos 30 minutos seguintes; as
  demais mensagens diretas são do dono. Se o telefone estiver longe, a ponte guarda a resposta até ele
  confirmar que a recebeu (no máximo 24 horas). A ponte lê o texto (não é ponta a ponta), e o
  aplicativo Meshtastic do dono continua vendo todas as mensagens diretas do rádio. Nada vai em modo
  radioamador. O dono desliga com `!bridge dm off`, que também apaga o que estiver guardado.
  [Guia](https://github.com/EduChacon/meshtastic-bitchat/blob/v1.0.0-beta.18/docs/bridge/PRIVATE.md).
- **Revisão independente do código antes da publicação,** com o que achou já corrigido: a ligação
  Bluetooth de uma conversa só muda com um pacote autenticado; telefones desconhecidos não tomam o
  lugar de uma conversa em uso; dois telefones com o mesmo apelido exigem `@apelido#xxxx`; mensagens
  sem PKI e reações não passam; a escolha `dm` fica gravada também no nRF52, num arquivo próprio.
- **Só simulado e compilado:** 223 verificações da criptografia, 2850 do fluxo completo e 26 da
  gravação do nRF52.

**O que a `1.0.0-beta.16` mudou em relação à `1.0.0-beta.15`:** pagamentos Cashu pelo LoRa,
experimentais.

- **Um token Cashu colado no chat público do Bitchat vai, inteiro, até as outras pontes do mesmo
  canal**, que o entregam aos celulares perto delas. Vão as próprias mensagens assinadas pelo
  celular de quem paga, em partes que só aparecem do outro lado quando todas chegam; uma parte
  perdida é pedida de novo. Quem paga recebe no chat `✓`, `✓?` ou `✗` com o motivo. No canal
  público `#bitchat`, só passam tokens travados para a chave de quem recebe (P2PK). A ponte não
  guarda nem gasta o token, e nenhum pedaço de token vai como texto. A confirmação vem por mensagem
  direta cifrada com as chaves dos dois rádios (PKI), o que prova quem respondeu.
  [Guia](https://github.com/EduChacon/meshtastic-bitchat/blob/v1.0.0-beta.18/docs/bridge/CASHU.md).
- As duas pontes precisam desta versão. Pontes MeshCore e Meshtastic não trocam pagamentos entre
  si. **Só simulado e compilado:** 8109 verificações novas e 1804 do fluxo completo; duas revisões
  independentes do código, com o que acharam já corrigido.

**O que a `1.0.0-beta.15` mudou em relação à `1.0.0-beta.14`:** só o T1000-E (experimental).

- **O Bitchat não encontrava a ponte no T1000-E.** Na ponte MeshCore para o mesmo aparelho, que usa
  a mesma camada de Bluetooth, o autor relatou a ponte pronta e nenhum telefone Bitchat conectado,
  nem com o Bitchat sozinho. A revisão do código achou a causa, que está também aqui: a biblioteca
  Bluetooth do nRF52 (Bluefruit) guarda apenas o endereço dos bytes do identificador do serviço e
  os lê de novo ao montar o anúncio; a ponte os montava numa área temporária da memória, já
  reaproveitada nesse momento. O rádio anunciava bytes sem sentido no lugar do serviço do Bitchat.
  Os identificadores agora ficam em memória permanente. Os aparelhos ESP32 usam outra biblioteca e
  não mudam. **Compilado; não ligado em aparelho.**

**O que a `1.0.0-beta.14` mudou em relação à `1.0.0-beta.13`:** correções de segurança e de
privacidade, a partir de uma revisão do código. **Só simuladas.**

- **Comandos de configuração vindos do ar:** um pacote LoRa que dizia vir do próprio rádio podia
  ligar, desligar ou mudar a ponte. Agora só vale o que vem do aplicativo conectado ao rádio.
- **`!ponte radios` só responde no aplicativo do próprio rádio.**
- **O recado só é trocado por um telefone ligado diretamente ao rádio.**
- **Restauração de configuração** apaga também a identidade, o recado e as opções da ponte, como
  já acontecia no T1000-E.
- **T1000-E:** o arquivo deixa de escrever o texto das mensagens na porta USB, como os demais; e
  não cria identidade a partir de números aleatórios incompletos.
- Ensaio no GitHub (Heltec V3 e T1000-E compilados com o firmware real) aprovado antes da publicação.
- [Roteiro de ensaio para a 1.0](https://github.com/EduChacon/meshtastic-bitchat/blob/v1.0.0-beta.18/docs/bridge/TESTING.md#roteiro-de-ensaio-para-a-10).

**O que a `1.0.0-beta.13` mudou em relação à `1.0.0-beta.12`:**

Funções da casa, por comando, no aplicativo Meshtastic conectado ao rádio ou no `#mesh` do
Bitchat ([detalhes](https://github.com/EduChacon/meshtastic-bitchat/blob/v1.0.0-beta.18/docs/bridge/DEFAULTS.md#funções-da-casa-a-partir-da-100-beta13)). **Só simuladas.**

- **`!ponte recado <texto>`**: recado da casa, entregue uma vez a cada 12 horas a cada telefone
  Bitchat que chega. Fica gravado. Qualquer pessoa perto do rádio pode trocá-lo.
- **`!ponte radios`**: nós ouvidos pelo LoRa nas últimas 24 horas, com saltos.
- **`!ponte bateria`** e aviso de bateria baixa no `#mesh`.
- **`!ponte sos <texto>`**: pedido de socorro ao canal, com a posição do rádio na precisão que o
  canal permite (sem posição, se o canal não compartilha). Um a cada cinco minutos.
- **`!ponte teste`**: teste de alcance entre pontes Meshtastic.
- **`!bridge prefix on`** e **`off`**: o ajuste `Prefix` do menu, agora também por texto.
- **T1000-E:** a escolha `!bridge link` passa a sobreviver ao reinício, e o recado fica gravado.
- A ponte **não** liga o GPS sozinha neste firmware; com o GPS ligado pelo operador, usa a hora
  dele, como antes.
- `!bridge help` passa a ter duas mensagens.
- O código novo passou por duas revisões independentes; as falhas achadas (respostas de socorro
  sem espaçamento, recado trocável a cada minuto, resultado do teste cortado, sinal de repetidor
  atribuído à outra ponte, `sos` de outros rádios descartado) foram corrigidas antes da publicação.
  Testes em computador: 982 verificações do núcleo e 1480 do fluxo.

**O que a `1.0.0-beta.12` mudou em relação à `1.0.0-beta.11`:**

- **Histórico, segunda parte.** A ponte passa a guardar também o que os telefones escrevem no
  `#mesh` perto do rádio, com a assinatura de quem escreveu, para quem chega depois. Quem chega só
  vê essas mensagens se já conheceu o autor antes (regra do próprio Bitchat). **Só simulado.**

**O que a `1.0.0-beta.11` mudou em relação à `1.0.0-beta.10`:**

- **`!bridge who`** (ou `!ponte quem`, em português): lista até doze nomes ouvidos no canal LoRa
  nas últimas seis horas, do mais recente ao mais antigo, e informa quantos não couberam. Vale no
  aplicativo Meshtastic conectado ao rádio e no `#mesh` do Bitchat, cujo `/who` só mostra quem
  está na malha Bluetooth. **Só simulado; não foi ensaiado em aparelho.**

**O que a `1.0.0-beta.10` mudou em relação à `1.0.0-beta.9`:**

- **Histórico para quem chega depois.** O texto que vem do LoRa passa a ser guardado mesmo sem
  telefone conectado: as últimas 24 mensagens, por até seis horas, só na memória do rádio. O
  telefone que chega recebe o que falta, pelo mesmo mecanismo que o Bitchat usa entre telefones
  ("ouvido aqui antes"). O relatório `!bridge` mostra `kept N`.
  [Detalhes e limites](https://github.com/EduChacon/meshtastic-bitchat/blob/v1.0.0-beta.10/docs/bridge/DEFAULTS.md#histórico-para-quem-chega-depois).
  **Só simulado; não foi ensaiado com o aplicativo real.**

**O que a `1.0.0-beta.9` mudou em relação à `1.0.0-beta.8`:**

- **Pacotes por país, ao lado do pacote normal.** `meshtastic-bitchat-1.0.0-beta.9-Brasil.zip`,
  `…-EUA.zip` e `…-Europa-e-Reino-Unido.zip`. São para entregar um rádio pronto a quem só vai usar
  o Bitchat: se o rádio **nunca teve região**, a ponte grava a do país na primeira partida
  (`ANZ`, `US` ou `EU_868`) e o aplicativo Meshtastic deixa de ser necessário. Rádio que já tem
  região não é alterado. O pacote normal continua sem definir região.
  [Detalhes e limites](https://github.com/EduChacon/meshtastic-bitchat/blob/v1.0.0-beta.9/docs/bridge/DEFAULTS.md#pacotes-por-país).
  Transmitir em faixa não permitida no lugar de uso pode ser proibido. **Só compilado; não foi
  ensaiado em aparelho.**

**O que a `1.0.0-beta.8` mudou em relação à `1.0.0-beta.7`:**

- **Guia dentro da ponte.** `!bridge guide` (em inglês) ou `!ponte guia` (em português) explica a
  ponte em quatro mensagens curtas: o que atravessa, como o texto do LoRa aparece, os limites e
  como ver o estado. Vale no aplicativo Meshtastic conectado ao rádio e também no `#mesh` do
  Bitchat, para quem só usa o Bitchat; ali a resposta é assinada pela ponte e sai no máximo uma
  vez a cada 30 segundos. A primeira linha acompanha o modo em uso (todo o texto, só o iniciado
  por `!lora`, ou sem LoRa). **Só simulado; não foi ensaiado em aparelho.**
- `!bridge help` foi encurtado para caber em uma mensagem e cita o guia.

**O que a `1.0.0-beta.7` mudou em relação à `1.0.0-beta.6`:**

- **`Battery saver` por texto.** O ajuste que já existia no menu da tela passa a ter comando,
  para rádios sem tela: `!bridge economy on` liga e `!bridge economy off` desliga, pelo
  aplicativo Meshtastic conectado ao próprio rádio. A escolha fica gravada e continua desligada
  de fábrica. O relatório `!bridge` passa a mostrar `Saver on` ou `Saver off`. O que o ajuste
  faz não mudou: anúncio Bluetooth cerca de uma vez por segundo, 1% de tempo de transmissão em
  vez de 10%, um texto por pessoa a cada 30 s depois da rajada e transmissão única no LoRa.
  Com ele ligado, o Bitchat e o aplicativo Meshtastic podem demorar mais para encontrar o
  rádio. O ganho de bateria não foi medido. **Só simulado; não foi ensaiado em aparelho.**

**O que a `1.0.0-beta.6` mudou em relação à `1.0.0-beta.5`:**

- **Ligação com o MeshCore pelo Bitchat.** Quando esta ponte e uma ponte
  [MeshCore–Bitchat](https://github.com/EduChacon/Meshcore-Bitchat) estão ao alcance Bluetooth
  dos mesmos telefones Bitchat, o que a ponte MeshCore traz ao Bitchat, `[MC nome] texto`, sai
  no canal do Meshtastic como `MC nome: texto`. Cada texto atravessa uma vez só: o que já veio
  da outra rede chega marcado e nenhuma ponte o leva de volta. Vem ligada; `!bridge link off`
  desliga e `!bridge link on` religa, pelo aplicativo Meshtastic conectado ao próprio rádio.
  Com mais de um lugar ligando as mesmas duas redes, o mesmo texto pode aparecer repetido.
  **Só simulada; não foi ensaiada em aparelho.**

**O que a `1.0.0-beta.5` mudou em relação à `1.0.0-beta.4`:**

- **Rádio sem tela.** Os modos do menu passam a ter comandos de texto, aceitos somente do
  aplicativo Meshtastic conectado ao próprio rádio: `!bridge off`, `!bridge on`,
  `!bridge local` (só Bluetooth) e `!bridge lora` (Bitchat + LoRa no canal em que o comando é
  enviado, que precisa ser secundário, com nome e chave). `!bridge help` lista os comandos.
  Vindos de outro rádio ou do Bitchat, não mudam nada.
- **O aplicativo Meshtastic encontra a ponte sem o menu.** O serviço do Meshtastic passa a
  constar da resposta de varredura do anúncio da ponte, com o nome do próprio rádio (o nome
  inteiro quando cabe em 11 caracteres; senão, `Mesh_` e os quatro dígitos finais). Antes, ele
  só aparecia na janela `Find Meshtastic app`, que depende de tela. **Isso muda o anúncio
  Bluetooth do Heltec V3 já ensaiado e não foi verificado em aparelho.**
- **`!bridge` com a ponte desligada** passa a orientar o comando `!bridge on`.
- **SenseCAP T1000-E, experimental.** O arquivo `EXPERIMENTAL-t1000-e-bitchat-<versão>.uf2`
  acompanha esta versão, à parte. Compila, mas **nunca foi ligado em aparelho**, não entra no
  ZIP de instalação nem nas verificações da versão, e grava-se por UF2, não pelo flasher. Antes
  de usar, ler [estado, riscos e roteiro](https://github.com/EduChacon/meshtastic-bitchat/blob/v1.0.0-beta.18/docs/bridge/T1000E.md).

O uso diário não exige o aplicativo Meshtastic: o canal `Bitchat` é criado pela ponte e a hora
pode vir do primeiro telefone Bitchat. A exceção é a região do LoRa, que um rádio nunca
configurado precisa receber uma vez de um cliente Meshtastic.

**O que foi medido no aparelho antes da `1.0.0-beta.4`.** O Bitchat se conecta ao rádio e se inscreve no serviço da
ponte, mas a ponte não recebe escrita alguma dele (`rx 0`), com o aplicativo Meshtastic aberto
ou fechado. O relógio estava certo, a ponte enviava o anúncio a cada 20 s e nada era recusado,
porque nada chegava. A `experimental.5`, anterior a estas mudanças, falhou do mesmo modo no
mesmo telefone. A causa **não está determinada**: o aplicativo só escreve quando o iOS informa
que a conexão aceita escrita sem resposta, e o código dele não tem outro modo de entregar
dados a um periférico.

**O que a `1.0.0-beta.4` mudou em relação à `1.0.0-beta.3`:**

- **Segundo caminho de dados.** Depois que o telefone se inscreve, a ponte procura, na mesma
  conexão, o serviço Bitchat que o próprio aplicativo publica e se inscreve nele. Os pacotes
  do telefone passam a chegar como notificações, e os da ponte saem como escritas de um quadro
  inteiro. É o caminho pelo qual dois telefones Bitchat trocam dados. Foi o caminho em uso na
  sessão relatada acima (`path 9`), em um aparelho.
- **Pedido imediato de MTU.** No MTU padrão de 23 bytes nada do que o aplicativo envia cabe em
  uma escrita; a ponte pede a troca ao conectar, em vez de esperar o telefone.
- **A ponte só fala com quem responde.** Sem o serviço do telefone, ela só envia por
  notificação a um telefone cujas escritas já chegaram, e repete a busca a cada 10 s enquanto
  ele estiver mudo.
- **Texto do LoRa em partes de até 96 bytes**, para que o quadro assinado caiba em uma escrita
  no MTU de 185 bytes.
- **Medições por conexão no `!bridge`**: MTU, criptografia, pareamento, inscrição, escritas e
  o caminho em uso. A tela mostra `Phones 0/1` para um telefone conectado e mudo.
- **`Starting LoRa` com contagem regressiva.**

**Correção de uma nota anterior:** o marcador de ponte de 22 bytes no anúncio já existia na
`experimental.5`; não foi introduzido na `1.0.0-beta`, como as notas da `1.0.0-beta.3`
afirmavam. A redução para 8 bytes, feita na `.3`, continua válida.

**O que a `1.0.0-beta.3` mudou:** comando de teste `!bridge` (ou `!ponte`), `!bridge reset` e
`Settings → Reconnect phones`, e o anúncio da ponte reduzido de 196 para 182 bytes.

**O que a `1.0.0-beta.2` mudou:** um único ZIP para todos os aparelhos; canal padrão `Bitchat`
recriado sempre que faltar; texto longo do Meshtastic entregue ao Bitchat em partes curtas; e
`Settings → Diagnostics`.

## O que muda em relação à `experimental.5`

- **`!lora` opcional.** Todo texto público do `#mesh` segue para o canal LoRa como
  `apelido: texto`. Em `Settings`, `LoRa: only !lora` volta a exigir o prefixo.
- **Conversa em grupo.** Filas Bluetooth maiores, cópias reconhecidas antes da conferência de
  assinatura, rajada de seis mensagens por pessoa em vez de uma a cada 30 s, repetição nativa
  do Meshtastic no canal e fim do bloqueio permanente entre duas pontes.
- **Texto longo** é dividido em até três partes em vez de ser recusado.
- **Hora após falta de energia.** Sem hora confiável, o primeiro telefone Bitchat que conecta
  fornece a hora. Um telefone próximo pode adiantar esse relógio até a hora confiável voltar.
- **Menu e tela de estado** em frases, com orientação do que fazer.
- **Oito aparelhos novos**, todos ESP32-S3.

[Mudanças, motivos, limites e evidência](https://github.com/EduChacon/meshtastic-bitchat/blob/v1.0.0-beta.20/docs/bridge/CHANGES.md).

**Atenção ao padrão novo:** qualquer pessoa que escreva no `#mesh` ao alcance da ponte tem o
texto publicado no canal LoRa `Bitchat`, cuja chave é pública.

## Baixar para instalar

Baixar **`meshtastic-bitchat-1.0.0-beta.20.zip`**. É um arquivo só, para todos os aparelhos. No
[flasher oficial](https://flasher.meshtastic.org/), escolher a placa, carregar o ZIP e usar
**Atualizar / Update**. Não usar **Apagar Flash e Instalar**. O flasher grava somente a
aplicação da placa escolhida; escolher a placa errada pode impedir o boot. Nas placas com
opção de interface colorida (MUI), deixar desmarcada.

Aparelhos: Heltec V3, Heltec V4 (OLED), Heltec Wireless Stick Lite V3, Heltec Wireless Tracker
V1.1, Heltec Wireless Paper, LILYGO T-Beam Supreme, Seeed XIAO ESP32-S3 com Wio-SX1262, LILYGO
T-Deck, Station G2 e Cardputer ADV com Cap LoRa-1262.

Não há binário para T1000-E, RAK4631, T-Echo, T-Beam clássico, T-LoRa32, T3-S3, Heltec V2,
Cardputer original nem para as variantes com interface colorida (`-tft`).

O `technical-package` traz os pacotes por modelo, o verificador e o
[roteiro opcional de backup](https://github.com/EduChacon/meshtastic-bitchat/blob/v1.0.0-beta.20/docs/bridge/WINDOWS_RECOVERY.md).

## Usar

A ponte sai configurada; os ajustes do menu são opcionais. Abrir o Bitchat perto do rádio e
conversar no `#mesh`. O canal padrão é comum a todas as pontes ao alcance do LoRa; para um
grupo fechado, escolher no menu um canal com chave própria. No rádio remoto com firmware original,
adicionar somente o canal `Bitchat` com a [chave pública](https://github.com/EduChacon/meshtastic-bitchat/blob/v1.0.0-beta.20/docs/bridge/DEFAULTS.md). O texto do canal
aparece no `#mesh` como `[MT nome do nó] texto`. Para mudar o modo: `System → Bitchat bridge`.
Em rádio sem tela valem os padrões automáticos.

## Verificação e arquivos técnicos

A publicação depende, para os dez alvos, de compilação, reconstrução idêntica, análise
estática e dos testes de host: protocolo com 19 vetores oficiais e 100.000 entradas
malformadas, adaptador Bluetooth, memória, menu, padrões, inicialização, pacotes e o fluxo
completo com três telefones e um rádio simulados. Nada disso equivale a ensaio com
controlador Bluetooth, iOS ou rádio reais.

`technical-package-1.0.0-beta.20.tar.gz` reúne fontes correspondentes, dependências,
licenças, símbolos, manifestos e resultados dos testes. Não é arquivo para o flasher.
A base permanece Meshtastic 2.7.26.54e0d8d.

## English

**New in `1.0.0-beta.20` (simulated and compiled, not tested on a device):** fixes from a general security and function review, and a check against the new Bitchat versions. Public text from Bitchat for Android now reaches LoRa: Android writes public text to the broadcast address (`FF FF FF FF FF FF FF FF`), where the iPhone app leaves the recipient out, and the bridge took the former for a message to one person, so public text, `!bridge` commands, history, the tunnel and Cashu payments sent from an Android phone did not pass; both now count as public. The bridge was checked against Bitchat 2.1.3 for iPhone and 2.2.0 for Android by reading both apps' code and with messages built the way they build them, not on a device. Known limits found (details in COMPATIBILITY.md, in Portuguese): the apps' spam filter (iPhone 2.1.1 or later, Android 2.1.0 or later), on by default, silently hides part of the LoRa text when the channel is busy or when the bridge hands over its history, so turn off "Spam Filter" in the app's info screen to see everything; with Android and a T1000-E bridge, private replies over about 165 bytes of text (the word list, for one) do not reach the phone; iPhone 2.0.0 and 2.1.0 sign some message sizes in a way the bridge does not check, so update the app; and iPhone 2.0.0 or later may show a private message to another phone as "Carried by a friend who may meet them" without the bridge carrying it. A full frame cache no longer stops the bridge: the oldest entry gives way, the bridge's own frames stay out, each link and each sender has a share, the bridge signs its own announce at most every 5 s, and a frame is remembered for 250 s. An unsigned frame that only names a phone spends that phone's share on the link it came on, and private tunnel traffic has a share per link. One link at its full share can still push a fresh frame out of the cache within about 100 s, so it may come back (a known limit, see SECURITY.md). Long Bitchat text, which the app compresses from 100 bytes, now reaches LoRa in up to three parts. Line breaks, including U+0085, U+2028 and U+2029, become spaces both ways, in text and in every name the bridge writes; standby looks for the text with line breaks made spaces on both sides, so an older bridge's copy is found too. `[MC name]` text crosses as `MC name (poster)`. Only an announce a phone sends itself (TTL 7) on its own link marks it as nearby, at most two per link and four per link number within 3 minutes over reconnections (at four, the newest from an earlier connection gives way, so a phone that comes later is not kept out by them; the one that gives way keeps its keys for 3 minutes, as before, while it stays in the table: it loses its place ahead of relayed ones, and may leave a full table sooner), so relayed identities no longer crowd out phones (the `1.0.0-beta.19` note said phones nearby always had a place; relayed announces broke that). Only identities announced since the current connection opened count, as link numbers are reused. One Bluetooth link is kept from Bitchat phones for the Meshtastic app: they get two on ESP32, one on nRF52. Only a bond made with the PIN counts as the owner's (a Just Works bond does not), and a device that connects without joining Bitchat can still take that link. A node's direct message reaches a Bitchat phone only as a reply (`Reply`) to one of that phone's last two messages, or with its `@nickname` (not verified: any phone announced here picks its own; the longest nickname that fits wins, unless a phone with a shorter one wrote to that node in the last 30 minutes, even if the longer one wrote too; then only the ID label or a reply to a phone whose nickname fits reaches one; a phone that wrote keeps its place in the table and its ID, which no device can then announce under another key, for those 30 minutes, and each phone has its own conversation with a node; no conversation under way gives way, a phone holds at most four, and with all eight under way, or four of the phone's own, one with a new node waits: before, the oldest of all gave way, so messages from others to other nodes took the writer's place and ID, and once that ID was announced under another name, another identity with the writer's nickname was left alone with it and got its answers). Only a phone connected here directly, whose latest direct announce came on its private chat's own connection after it opened, writes to a LoRa node; the others are told to connect directly, a phone heard only through another no longer writes over LoRa, and the confirmation shows the nickname the message went out under. The chat proves the ID, not the signing key and nickname announced with it: a device that announced a phone's ID first, with a key and nickname of its own, had that phone's message go out under its nickname (and the phone's conversation then held its keys). Known limit: "direct" is the TTL, which Bitchat does not sign, so such a device on the phone's way here that passes on its packets with TTL 7 still does this, may get the answer written to the phone's real nickname, and the phone's ID stays with the device's key until 30 minutes after the last message (see SECURITY.md). Kept mail reaches a phone back on another link. `!ponte` answers in Portuguese throughout, and `!ponte ajuda` lists the commands. The radio is asked to repeat LoRa text only when a relaying neighbour was heard within 2 hours; junk payment parts get at most one direct refusal a minute, a payment too late for the phones is announced as late only when both of the payer's signatures check out and its token passes the same rules as a fresh one, all payment answers share one budget (three in a row, then one a minute), the same payment (number and message, whatever its TTL) is answered once in 250 s while the same message under another number is answered on its own, a refusal of parts broken on purpose around the real number and message is kept apart and none follows an answer, requests for missing parts stay outside that budget (junk parts make the bridge ask up to twice per open payment, within its airtime share: a known limit), and payment answers go ahead of text at most twice in a row. Timers, the note's delivery list, the names heard on LoRa and the IDs held for nearby phones survive the 49.7-day `millis()` wrap. The clock floor stops ten years after the build, and a lower trusted time replaces it at once (written at most once in ten minutes while it keeps stepping back, and before deep sleep or a restart that tells the modules, the firmware's usual path; one that does not, such as a restart from the web server, nRF52 DFU or a fault, or on ESP32 the timed deep sleep of the ROUTER and ROUTER_LATE roles, low battery included, leaves the earlier floor; on nRF52 a lower time was written at most once a day, and now follows the ten-minute rule); a GPS ahead by less than that still sets it, and the owner clears it by connecting the Meshtastic app once, or with NTP or a correct GPS (a wrong GPS must be turned off first; see SECURITY.md). A note kept by an older version is cleaned of line breaks on load. No-PIN mode is documented in SECURITY.md. 12042 end-to-end checks.

**One device reported working, on the previous version.** With `1.0.0-beta.4` on a Heltec V3 and Bitchat iOS 1.8.0, the operator reported the phone recognised (`Phones 1/1`, `People 2`) and text in both directions (`LoRa out 2 in 1`); the `!bridge` report of that session showed the new path in use (`path 9`, `in 230 out 59`, `wr 0`). It is one session on one device, with no endurance test. Versions up to `1.0.0-beta.3` did not exchange messages with the app: the phone connects and subscribes to the bridge service, but the bridge receives no write from it, with the Meshtastic app open or closed. The earlier `experimental.5` fails the same way on the same phone. The cause is not determined; the app only writes when iOS reports that the link accepts writes without response, and it has no other way to deliver data to a peripheral.

**New in `1.0.0-beta.18` (compiled, not tested on a device):** T1000-E only. Private chat with a T1000-E bridge did not open on a device (MeshCore port). The iPhone app pads private packets to 256 bytes and cuts a packet larger than a write into fragments one byte larger than the link takes, which never arrive. The T1000-E link took 244 bytes per write; ATT MTU 260 now takes the whole packet. Private messages over about 150 characters still do not reach a T1000-E.

**New in `1.0.0-beta.17` (simulated and compiled, not tested on a device):** experimental private chats. The bridge shows up in Bitchat's people list; a private chat with it takes the same words as the public commands (`battery`, `who`, `guide`, `test`, `note`, `sos`, `bridge`) and answers only there, with Noise encryption, checked byte for byte against an independent implementation. In that chat, `@name text` goes as a PKI-encrypted direct message to the Meshtastic node of that name, only if the owner marked it as a favourite; any other name gets the same refusal. The node's reply comes back to the chat when it starts with the phone's `@nickname` or arrives within 30 minutes; it waits up to 24 hours for an absent phone, until the phone confirms it. The bridge reads that text (not end to end), the owner's Meshtastic app still sees every direct message of the radio, nothing goes in ham mode, and `!bridge dm off` turns it off and wipes what is kept. An independent review was done before release and its findings fixed.

**New in `1.0.0-beta.16` (simulated and compiled, not tested on a device):** experimental Cashu payments over LoRa. A Cashu token pasted in Bitchat's public chat travels whole, as the payer's own signed frames in parts that only show once all arrive, to the other bridges on the channel, which hand it to the phones near them; on the public `#bitchat` channel only P2PK-locked tokens go. The answer comes as a PKI direct message, which proves the answering node. No token piece ever goes as text.

**New in `1.0.0-beta.15` (compiled, not tested on a device):** T1000-E only. Bluefruit's `BLEUuid` keeps a pointer to a 128-bit UUID and reads it again when the advertisement is built; the bridge built the bytes in a temporary array, so the T1000-E advertised garbage instead of the Bitchat service and no phone found it (reported on the MeshCore bridge for the same device, which shares this layer). The UUID bytes now live in static arrays. ESP32 boards are unchanged.

**Added in `1.0.0-beta.14` (simulated and compiled, not tested on a device):** security and privacy fixes from a code review: settings commands are accepted only from the Meshtastic app connected to the radio (a LoRa packet claiming the radio's own node number was accepted before); `!bridge radios` answers only in that app; the house note is changed only by a phone connected directly to the radio; a configuration reset also clears the bridge identity, note and options; the T1000-E file no longer prints message text on USB serial and refuses an identity from an incomplete random fill.

**Added in `1.0.0-beta.13` (simulated and compiled, not tested on a device):** house functions by text command, from the Meshtastic app connected to the radio or from Bitchat `#mesh`: a house note (`!bridge note <text>`, `!ponte recado`) given once every 12 hours to each phone that arrives; `!bridge battery` and a one-time low-battery warning; `!bridge radios`, the nodes heard over LoRa in the last day; `!bridge sos <text>`, a help request to the channel with the radio's position at the channel's position precision; `!bridge test`, a range test answered by other bridges with their signal; `!bridge prefix on`/`off`. On the T1000-E the `link` choice and the note now survive a restart. The bridge does not turn the GPS on by itself in this firmware.

**Added in `1.0.0-beta.12` (simulated and compiled, not tested on a device):** the public history also keeps what phones write in `#mesh` near the radio, under their own signatures, for phones that arrive later; a newcomer shows them only if it met the author before, as the app itself does.

**Added in `1.0.0-beta.11` (simulated and compiled, not tested on a device):** `!bridge who` (or `!ponte quem`, in Portuguese) lists up to twelve names heard on the LoRa channel in the last six hours, the latest first, from the Meshtastic app connected to the radio or from Bitchat `#mesh`, whose own `/who` only shows the Bluetooth mesh.

**Added in `1.0.0-beta.10` (simulated and compiled, not tested against the real app):** the bridge keeps the text it brings from LoRa, signed, even with no phone connected: the last 24 messages for up to six hours, in memory only. A phone that arrives gets the ones it lacks through the app's own public-history sync; `!bridge` shows `kept N`.

**Added in `1.0.0-beta.9` (compiled, not tested on a device):** one package per country beside the normal one (`…-Brasil.zip`, `…-EUA.zip`, `…-Europa-e-Reino-Unido.zip`), meant for handing a ready radio to someone who will only use Bitchat. If the radio never had a region, the bridge stores the country's one on first start (`ANZ`, `US` or `EU_868`), so the Meshtastic app is not needed; a radio that already has a region is left alone, and the normal package still sets none. Transmitting on a band not allowed where the radio is used may be illegal.

**Added in `1.0.0-beta.8` (simulated and compiled, not tested on a device):** a guide inside the bridge. `!bridge guide` (English) or `!ponte guia` (Portuguese) explains it in four short messages, from the Meshtastic app connected to the radio or from Bitchat `#mesh` itself, where the signed answer is sent at most every 30 seconds. The first line follows the mode in use. `!bridge help` now fits one message and names the guide.

**Added in `1.0.0-beta.7` (simulated and compiled, not tested on a device):** the screen menu's `Battery saver` can be chosen by text, for radios without a screen: `!bridge economy on` and `!bridge economy off`, from the Meshtastic app connected to the radio itself. The choice is stored and stays off by default; `!bridge` shows `Saver on` or `Saver off`. What the setting does is unchanged (Bluetooth advertising about once a second, 1% extra airtime instead of 10%, one text per person every 30 s after the burst, single LoRa transmission); with it on, apps may take longer to find the radio. The battery gain was not measured.

**Added in `1.0.0-beta.6` (simulated and compiled, not tested on a device):** text that a [MeshCore–Bitchat bridge](https://github.com/EduChacon/Meshcore-Bitchat) brings to Bitchat (`[MC name] text`) is taken to the Meshtastic channel once, as `MC name: text`, when both bridges are within Bluetooth range of the same Bitchat phones; text that already crossed is marked and never crosses again; on by default, `!bridge link off` / `!bridge link on`.

**Since `1.0.0-beta.4` (simulated and compiled, not tested on a device):** text commands for radios without a screen, accepted only from the Meshtastic app connected to the radio itself (`!bridge off`, `!bridge on`, `!bridge local`, `!bridge lora` on the channel where it is sent, `!bridge help`); the Meshtastic service and the radio's own name in the scan response of the bridge advertisement, so that app finds the radio without the screen menu (this changes the advertisement of the Heltec V3 already tried); and a separate, experimental `EXPERIMENTAL-t1000-e-bitchat-<version>.uf2` for the SenseCAP T1000-E, which compiles but has never run on a device and is outside the release checks.

**From `1.0.0-beta.3` to `1.0.0-beta.4`:** a second data path, in which the bridge looks for the Bitchat service the app itself publishes, over the same link, and subscribes to it, so the phone's packets arrive as notifications and the bridge's leave as whole-frame writes (the path in use in the session reported above); an MTU exchange requested on connect; notifications only to phones whose writes have arrived; LoRa text in parts of at most 96 bytes; per-link measurements in `!bridge`; `Phones talking/subscribed` on the screen; a real countdown for `Starting LoRa`. Correction: the 22-byte bridge marker was already present in `experimental.5`, not introduced in `1.0.0-beta` as the `1.0.0-beta.3` notes said.

This version was checked by host simulation and compilation only. The other nine targets were only compiled; eight never ran any version of the bridge.

Changes since `experimental.5`: `!lora` is optional (every public `#mesh` message goes to the LoRa channel
as `nick: text`; `Settings → LoRa: only !lora` restores the prefix); group chat losses fixed
(deeper Bluetooth queues, relayed copies recognised before signature checks, a burst of six
messages per person, Meshtastic's own retransmission, no permanent block between two bridges);
long text is split in up to three parts; a radio without a trusted clock takes the time from
the first Bitchat phone that connects (a nearby phone can push that clock ahead until a
trusted source returns); plain-language menu and status; eight more ESP32-S3 devices.

Download the single `meshtastic-bitchat-1.0.0-beta.20.zip`, select the board in the official flasher,
load the ZIP and use **Update**. Do not erase flash. The bridge comes configured; menu
adjustments are optional. With the new default, anyone writing
in `#mesh` within reach of the bridge has that text published on the public `Bitchat` LoRa
channel. [Details in English](https://github.com/EduChacon/meshtastic-bitchat/blob/v1.0.0-beta.20/docs/bridge/CHANGES.md#english).
