"""Itens 1 e 2 da seção 11 contra um Mosquitto de verdade. Chamado por rodar.sh, que põe os logins no ambiente."""

import os
import queue
import ssl
import sys
import time

import paho.mqtt.client as mqtt

TLS, WS = int(os.environ["PORTA_TLS"]), int(os.environ["PORTA_WS"])
CA = os.environ["CA"]
A, SA = "sitio_a", os.environ["SENHA_A"]
B, SB = "sitio_b", os.environ["SENHA_B"]
VELHA = os.environ["SENHA_VELHA"]
CID = "0123456789abcdef"
ESPERA = 2.0
falhas = 0
feitos = 0


def confere(nome, ok, detalhe=""):
    global falhas, feitos
    feitos += 1
    falhas += not ok
    print(("ok    " if ok else "FALHA ") + nome + (f": {detalhe}" if detalhe and not ok else ""), flush=True)


class Cliente:
    def __init__(self, via, usuario=None, senha=None, ca=CA, endereco="127.0.0.1"):
        self.recebidas, self.sinal, self.caiu = queue.Queue(), queue.Queue(), False
        ws = via == "ws"
        self.c = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, transport="websockets" if ws else "tcp")
        if ws:
            self.c.ws_set_options(path="/mqtt")
        else:
            self.c.tls_set(ca_certs=ca, cert_reqs=ssl.CERT_REQUIRED)
        if usuario is not None:
            self.c.username_pw_set(usuario, senha)
        self.c.on_connect = lambda c, u, f, motivo, p: self.sinal.put(motivo)
        self.c.on_message = lambda c, u, m: self.recebidas.put((m.topic, len(m.payload), bytes(m.payload[:80])))
        self.c.on_disconnect = lambda *_: setattr(self, "caiu", True)
        self.motivo = None
        try:
            self.c.connect(endereco, WS if ws else TLS, 30)
            self.c.loop_start()
            self.motivo = self.sinal.get(timeout=10)
        except Exception as e:  # recusa pode vir como erro do socket ou do TLS
            self.motivo = e
        self.entrou = isinstance(self.motivo, mqtt.ReasonCode) and not self.motivo.is_failure

    def assina(self, *topicos):
        for t in topicos:
            self.c.subscribe(t, 1)
        time.sleep(0.5)
        return self

    def publica(self, topico, dados, retida=False):
        self.c.publish(topico, dados, 1, retida)

    def chegou(self, espera=ESPERA):
        fim, lista = time.time() + espera, []
        while time.time() < fim:
            try:
                lista.append(self.recebidas.get(timeout=0.1))
            except queue.Empty:
                pass
        return lista

    def fim(self):
        self.c.disconnect()
        self.c.loop_stop()


def login():
    for via in ("tls", "ws"):
        for nome, u, s in (
            ("sem login", None, None),
            ("senha errada", A, "errada"),
            ("senha vazia", A, ""),
            ("senha de outra fazenda", A, SB),
            ("usuário que não existe", "ninguem", SA),
            ("senha trocada", B, VELHA),
        ):
            c = Cliente(via, u, s)
            confere(f"{via}: {nome} é recusado", isinstance(c.motivo, mqtt.ReasonCode) and c.motivo.is_failure, str(c.motivo))
            c.fim()
        c = Cliente(via, A, SA)
        confere(f"{via}: login certo entra", c.entrou, str(c.motivo))
        c.fim()
    c = Cliente("tls", A, SA, ca=None)
    confere("tls: certificado de autoridade desconhecida é recusado", isinstance(c.motivo, ssl.SSLError), str(c.motivo))


def separacao():
    for via in ("tls", "ws"):
        gw_b = Cliente("tls", B, SB).assina(f"fazenda/{B}/app/+/pedido")
        app_b = Cliente(via, B, SB).assina(f"fazenda/{B}/gw/#")
        # Retida antes de A assinar: também não pode vir na assinatura.
        gw_b.publica(f"fazenda/{B}/gw/resumo", b"retido", True)
        time.sleep(0.5)
        a = Cliente(via, A, SA).assina("#", f"fazenda/{B}/#", "fazenda/+/gw/resumo", "fazenda/#", "+/+/+/+", "$SYS/#",
                                       f"fazenda/{A}/#")
        gw_b.publica(f"fazenda/{B}/gw/resumo", b"ao vivo", True)
        gw_b.publica(f"fazenda/{B}/gw/resposta/{CID}", b"resposta")
        a.publica(f"fazenda/{A}/gw/resumo", b"de A")
        de_a = a.chegou()
        confere(f"{via}: A recebe o que é seu", any(m[0] == f"fazenda/{A}/gw/resumo" for m in de_a), str(de_a))
        confere(f"{via}: A não recebe nada de fora", all(m[0].startswith(f"fazenda/{A}/") for m in de_a), str(de_a))
        de_b = app_b.chegou(0.5)
        confere(f"{via}: B recebe os dois resumos e a resposta", len(de_b) == 3, str(de_b))

        a.publica(f"fazenda/{B}/app/{CID}/pedido", b"intruso")
        a.publica(f"fazenda/{B}/app/x/pedido", b"intruso")
        a.publica(f"fazenda/{B}/gw/resumo", b"intruso", True)
        confere(f"{via}: pedido de A não chega ao gateway B", not gw_b.chegou())
        confere(f"{via}: resumo falso de A não chega ao app B", not app_b.chegou(0.5))
        app_b.publica(f"fazenda/{B}/app/{CID}/pedido", b"do dono")
        confere(f"{via}: pedido do app B chega ao gateway B", [m[2] for m in gw_b.chegou()] == [b"do dono"])
        novo = Cliente(via, B, SB).assina(f"fazenda/{B}/gw/resumo")
        confere(f"{via}: a retida de B segue a dela", [m[2] for m in novo.chegou(1)] == [b"ao vivo"])
        gw_b.publica(f"fazenda/{B}/gw/resumo", b"", True)  # apaga a retida para a próxima volta
        time.sleep(0.5)
        for c in (gw_b, app_b, a, novo):
            c.fim()


def curinga():
    # rodar.sh pôs à força um usuário "+" no arquivo de senhas: a segunda barreira é o próprio Mosquitto.
    c = Cliente("tls", "+", SA)
    if c.entrou:
        c.assina("fazenda/+/#", "fazenda/+/gw/resumo")
        confere("usuário + não lê as outras fazendas", not c.chegou())
    else:
        confere("usuário + nem entra", True)
    c.fim()


def tamanho():
    for via in ("tls", "ws"):
        app = Cliente(via, A, SA).assina(f"fazenda/{A}/gw/resposta/{CID}")
        gw = Cliente("tls", A, SA)
        gw.publica(f"fazenda/{A}/gw/resposta/{CID}", b"x" * 32768)
        confere(f"{via}: resposta de 32 KB passa", [m[1] for m in app.chegou()] == [32768])
        gw.publica(f"fazenda/{A}/gw/resposta/{CID}", b"x" * 41000)
        chegou = app.chegou()
        confere(f"{via}: mensagem acima de max_packet_size não passa", not chegou, str(chegou)[:80])
        confere(f"{via}: e o servidor derruba quem a mandou", gw.caiu)
        gw.c.loop_stop()
        app.fim()


def acesso_de_b(ativo):
    for via in ("tls", "ws"):
        b = Cliente(via, B, SB)
        confere(f"{via}: B {'volta a entrar com a mesma senha' if ativo else 'desativado é recusado'}", b.entrou == ativo, str(b.motivo))
        a = Cliente(via, A, SA)
        confere(f"{via}: A continua entrando", a.entrou, str(a.motivo))
        a.fim()
        b.fim()


if len(sys.argv) > 1:
    acesso_de_b(sys.argv[1] == "--reativar")
else:
    login()
    separacao()
    curinga()
    tamanho()
print(f"{feitos} verificações, {falhas} falhas")
sys.exit(1 if falhas else 0)
