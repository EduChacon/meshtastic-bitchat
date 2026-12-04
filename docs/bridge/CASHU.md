# Pagamentos Cashu pela ponte (experimental, a partir da `1.0.0-beta.16`)

Um token Cashu (dinheiro eletrônico em bitcoin) colado no chat público do Bitchat é levado pela
ponte, pelo LoRa do Meshtastic, até as outras pontes do mesmo canal, que o entregam aos celulares
perto delas. É o mesmo funcionamento da ponte MeshCore, descrito em detalhe no
[guia dela](https://github.com/EduChacon/Meshcore-Bitchat/blob/main/docs/bitchat/CASHU.md): como
pagar, o que se garante, as mensagens da ponte e o roteiro de ensaio.

**Nada disso foi ligado em aparelho.** Passou nos testes em computador (descompressão, leitura de
tokens, o túnel e o fluxo completo com telefones e rádio simulados) e na compilação do GitHub.

## O que é igual à ponte MeshCore

a) Vão pelo LoRa as próprias mensagens assinadas pelo celular de quem paga (o anúncio e a mensagem
do token), em partes que só aparecem do outro lado quando todas chegam. Uma parte perdida é
pedida de novo, até duas vezes.

b) No canal público da ponte (`#bitchat`, de chave conhecida), só passam tokens em que todas as
provas estão travadas por chave (P2PK). Num canal de chave própria, de 32 bytes, passa também o
token sem trava, com o risco descrito no guia.

c) Nenhum token vai como texto pelo LoRa, e do LoRa para o Bitchat não passa texto que nomeie um
token nem que tenha 40 ou mais letras e números seguidos, sem espaço.

d) As mensagens da ponte, em português, são as mesmas.

## O que é próprio do Meshtastic

a) **Pacotes.** As partes vão como pacotes `PRIVATE_APP` no canal de texto da ponte, de até 200
bytes (o MeshCore usa 160).

b) **Confirmação.** A ponte de destino responde com uma mensagem direta à ponte de quem paga. O
Meshtastic a cifra com as chaves dos dois rádios (PKI) quando conhece a do outro, e isso prova
quem respondeu: só então a ponte de quem paga mostra `✓` com o nome do rádio. Sem a chave, a
resposta vai a todos no canal e chega como `✓?` (`não conferida`); confirme com quem recebe. A
ponte de destino manda as duas, a direta e a geral, porque a de quem paga pode ainda não conhecer a
chave dela; a conferida vale mais. As chaves vêm das informações de nó ("NodeInfo") que os rádios
trocam sozinhos. A conferência prova qual nó respondeu, não que ele seja a ponte certa: confira se
o nome é o da ponte de quem recebe. Uma recusa (partes que não formam um pagamento válido) só vai
como mensagem direta, a um nó cuja chave a ponte conhece, e no máximo uma por minuto: qualquer um no
canal pode mandar partes, e as recusas não podem gastar o tempo de ar da ponte. Todas as respostas
(entregue, sem telefones, atrasado, recusa) saem de um orçamento só: três seguidas, depois uma por
minuto. O mesmo pagamento (mesmo número e mesma mensagem, também quando chega repassado com outro
TTL) ouvido de novo em 250 s não recebe outra resposta nem gasta esse orçamento. A mesma mensagem com
outro número de pagamento é respondida à parte, para que uma cópia mandada antes com um número
alheio não tome a resposta do pagamento verdadeiro; essa cópia, e a que chega depois dos 250 s,
gasta o orçamento. A recusa de partes quebradas de propósito em torno do número e da mensagem
verdadeiros fica à parte e também não toma a resposta dele, e nenhuma recusa segue uma resposta já
dada. Um pagamento que chega tarde demais para os
celulares só é anunciado como atrasado quando as duas assinaturas de quem paga conferem e o token
passa pelas mesmas regras de um pagamento em tempo; senão, recebe a recusa. As respostas passam à
frente do texto que espera o LoRa, mas no máximo duas seguidas.

Limite conhecido: os pedidos das partes que faltam não têm esse orçamento. Uma parte avulsa, de
qualquer nó, abre um pagamento à espera (há dois lugares), e a ponte pede o que falta até duas vezes
por pagamento, depois de 12 s sem partes novas. Esses pedidos entram na conta de tempo de ar da
ponte (10%), mas quem manda partes falsas sem parar a faz gastar parte dessa conta com eles, e o
texto da ponte pode atrasar: no ensaio, uma parte falsa a cada 13 s levou a 20 pedidos em 160 s.

c) **Pontes MeshCore e Meshtastic não trocam pagamentos entre si**: são redes de rádio
diferentes. Duas pontes Meshtastic, ou duas MeshCore, sim.

d) O túnel de laboratório (`Advanced: tunnel`) é outra coisa e não leva pagamentos.

## Para quem desenvolve

- `src/bridge/BridgeInflate.*` e `src/bridge/BridgeCashu.*`: os mesmos da ponte MeshCore.
- `src/bridge/BridgePayTunnel.*`: o túnel da ponte MeshCore, com os nomes `Pay*` (para não se
  confundir com o túnel de laboratório) e partes de 200 bytes.
- `src/bridge/BridgePayments.cpp`: regras, mensagens, envio e entrega.
- Testes: `python3 tools/bridge/test_host.py --crypto-dir <Crypto 0.4.0>` (inclui os testes dos
  pagamentos) e `python3 tools/bridge/test_flow.py --crypto-dir <Crypto 0.4.0>`.
