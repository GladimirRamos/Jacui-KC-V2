# 🧪 Guia de Teste - Alteração Linha 1829

## ✅ Alteração Implementada
Mudança de `<=` para `<` na função `getScheduledMotorOff()`:
- **Linha 1825**: `time.secDay < schedule.horaDesligaSec` (caso 1)
- **Linha 1829**: `time.secDay < schedule.horaDesligaSec` (caso 2)

---

## 🔧 Próximos Passos

### 1. **Compilar e Gravar o Firmware**
```bash
# No PlatformIO
platformio run -e levante --target upload
```

### 2. **Monitorar Serial a Noite Toda**
Deixe o monitor serial aberto das **23:00 até 07:00** para capturar todo o ciclo.

---

## 🔍 Logs a Procurar

### **Esperado - Sucesso** ✅
```
[RTC] RTC: 27.11.2026 - 05:00:00 Wday=4 SecDay=18000
[RTC] Relógio calibrado automaticamente
[RTC] RTC: 27.11.2026 - 06:00:00 Wday=4 SecDay=21600
[IO] Agenda: diaAtivo=1 dentroHorario=0 secDay=21600 liga=84600 desliga=21600
[IO] Reconciliacao AGENDA: esperado=LIGADO  atual=DESLIGADO
[IO] Pulso LIGAR solicitado por agendamento
```

### **Falha - RTC Inválido** ❌
```
[IO] RTC indisponivel ou horario invalido. Ignorando controle por agenda.
```
- **Significado**: RTC desincronizou ou bateria fraca
- **Ação**: Verificar ano do RTC, bateria CR2032

### **Falha - Nível Baixo** ❌
```
[IO] Pulso LIGAR bloqueado (agenda ciclo): nível do valo (XX) abaixo do mínimo (20)
```
- **Significado**: Nível de água < 20% (Min configurado)
- **Ação**: Aumentar valor de Min ou verificar consumo noturno

### **Falha - Outros** ❌
```
[IO] Nao foi possivel solicitar pulso ao entrar em AGENDA
```
- **Significado**: Sistema está processando outro pulso
- **Ação**: Verificar se há conflito com outros acionamentos

---

## 📊 Timeline Esperada

| Hora | Evento | Log Esperado |
|------|--------|-------------|
| 23:30:00 | Desligar por agenda | `Pulso DESLIGAR solicitado por agendamento` |
| 23:30:03 | Motor desligou | Motor status muda para DESLIGADO |
| 05:00:00 | NTP sincroniza | `Relógio calibrado automaticamente` |
| 06:00:00 | Ligar por agenda | `Pulso LIGAR solicitado por agendamento` |
| 06:00:04 | Motor ligou | Motor status muda para LIGADO |

---

## 💾 Como Capturar Logs Completos

### **Opção 1: Monitor Serial do VS Code**
1. Abra o monitor serial (ícone PlatformIO)
2. Deixe aberto a noite toda
3. Copie os logs quando acordar

### **Opção 2: Redirecionar para Arquivo**
```bash
# Se tiver ferramentas como picocom ou minicom
picocom /dev/ttyUSB0 -b 115200 > logs_agenda.txt 2>&1
# ou no Windows
mode COM3:115200,N,8,1

# Depois abra com um terminal serial e deixe registrando
```

### **Opção 3: App Blynk**
O app já mostra alguns logs via `queueLogf()`, mas nem todos aparecem.

---

## ⚠️ Possíveis Resultados

### **Resultado 1: SUCESSO** ✅
- Motor desliga em 23:30
- Motor liga em 06:00
- Logs: `Pulso LIGAR solicitado por agendamento`

**Conclusão**: Alteração `<=` → `<` resolveu!

### **Resultado 2: AINDA FALHA + RTC Inválido** ❌
- Motor desliga em 23:30
- Motor NÃO liga em 06:00
- Logs: `RTC indisponivel ou horario invalido`

**Conclusão**: O RTC desincroniza APÓS 05:00
**Solução**: 
- Verificar bateria RTC (pode estar fraca)
- Implementar sincronização NTP secundária às 05:50

### **Resultado 3: AINDA FALHA + Nível Baixo** ❌
- Motor desliga em 23:30
- Motor NÃO liga em 06:00
- Logs: `Pulso LIGAR bloqueado (agenda ciclo): nível`

**Conclusão**: Nível de água caiu abaixo de 20%
**Solução**:
- Aumentar Min de 20% para 10-15%
- Verificar se consumo noturno é excessivo

### **Resultado 4: AINDA FALHA + Nível OK + RTC OK** ❌
- Todos os logs aparecem corretos
- Motor ainda não liga
- Nenhuma mensagem de erro

**Conclusão**: Pode ser problema na eletrônica de acionamento
**Solução**: Verificar sinais do pulse no osciloscópio

---

## 📝 Relatório para Próxima Sessão

Quando testar, capture:

1. **Data/Hora do teste**: ___/___/______
2. **Hora que desligou**: __:__:__
3. **Hora que deveria ligar**: __:__:__
4. **Motor ligou?**: ☐ Sim ☐ Não ☐ Parcialmente
5. **Logs capturados**: (copie os principais)
6. **Nível de água às 06:00**: ____%
7. **Observações**: _________________________________

---

## 🎯 Próximas Ações Baseado em Resultado

**Se SUCESSO** → Testar 3 noites seguidas para confirmar estabilidade

**Se FALHA por RTC** → Implementar sincronização NTP secundária

**Se FALHA por Nível** → Reconfigurar Min para 10-15%

**Se FALHA por outro motivo** → Investigar mais a fundo (pode ser hardware)

---

## ✅ Checklist Antes de Testar

- [ ] Código compilado e gravado no ESP32
- [ ] Monitor serial aberto e conectado
- [ ] Configuração de agenda ainda está 23:30 → 06:00?
- [ ] Nível de água está razoável (> 30%)?
- [ ] Controle de nível ativado?
- [ ] WiFi/Internet estarão disponíveis a noite?

---

Boa sorte no teste! Volta aqui com os logs quando tiver resultado 🚀
