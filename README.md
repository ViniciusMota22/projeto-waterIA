# WaterIA — monitoramento com ESP32

Painel Flask para receber **somente as leituras enviadas com `source: "esp32"`** pelo firmware do ESP32 com sensor ultrassônico, guardar histórico SQLite, calcular nível e emitir alertas de quedas atípicas.

**Não existe gerador de leituras neste projeto.** O painel mostra valores vazios até receber dados; perder sinal deixa o dispositivo offline após cerca de 12 segundos. Há calibração de medidas físicas e detector de anomalias via Isolation Forest (após 20 medições), além da regra de queda rápida.

## Iniciar no CMD do Windows

Na pasta que contém `app.py`:

```cmd
py -m pip install -r requirements.txt
py app.py
```

Abra `http://127.0.0.1:5000` no navegador. O banco `data/wateria.db` é criado automaticamente, inicialmente sem medições.

## Conectar o ESP32

1. Conecte o sensor ao ESP32 conforme os pinos do firmware `esp32_wateria/esp32_wateria.ino` (TRIG 26 e ECHO 27, com divisor de tensão no ECHO para proteger o ESP32).
2. No firmware configure `WIFI_SSID` e `WIFI_PASSWORD`.
3. No CMD do computador, execute `ipconfig` e anote o endereço IPv4 na mesma rede Wi-Fi do ESP32.
4. Altere `API_URL` no firmware para `http://IP-DO-PC:5000/api/readings` — **não** use `127.0.0.1` no ESP32.
5. Envie o firmware pela Arduino IDE e abra o Monitor Serial em 115200 baud.
6. Mantenha `py app.py` em execução e permita a porta 5000 no firewall da rede privada, se necessário.
7. No painel, abra **Calibração** e informe as distâncias *reais* quando o tanque está vazio/cheio, altura e capacidade reais.

Exemplo de formato enviado **pelo firmware do ESP32** (não é uma instrução para gerar dados fictícios):

```json
{"distance_cm": 28.4, "device_id": "wateria-esp32", "source": "esp32"}
```

## Rotas

- `GET /api/status`: última medição real gravada, estado online recente e alerta.
- `GET /api/readings`: histórico filtrado para fonte `esp32`.
- `POST /api/readings`: recebe distância, com `source: "esp32"` obrigatório; rejeita outras fontes.
- `GET` / `PUT /api/settings`: calibração.
- `GET /api/alerts`: alertas.
- `POST /api/alerts/<id>/ack`: reconhecer um alerta.

Rotas de cenários, botões de simulação e programa simulador foram removidos. Não há dados de demonstração no pacote. **A indicação de origem por JSON não autentica um dispositivo físico**: qualquer cliente na rede capaz de enviar uma requisição com `source: "esp32"` ainda pode enviar dados. Para autenticação real, use token individual ou outra proteção de rede. Não exponha Flask diretamente à internet.

O sistema identifica alterações anormais de nível, mas não consegue afirmar sozinho a ocorrência de vazamento. O JSN-SR04T pode ter zona cega: verifique as especificações de seu modelo e escolha dimensões adequadas para o reservatório.
