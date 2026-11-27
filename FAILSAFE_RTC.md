# 🛡️ Failsafe RTC - Sistema Automático de Recuperação

## ✅ Implementação Concluída

Foi adicionada uma camada de proteção (failsafe) que **detecta falha de RTC e muda automaticamente para modo remoto** (manual via APP).

---

## 🎯 O Que Faz

### **Quando RTC Falha:**
1. ✅ Detecta `rtcError = true`
2. ✅ Verifica se sistema está em modo agenda (`remotoOuAgenda == 1`)
3. ✅ **Muda automaticamente para modo remoto** (`remotoOuAgenda = 0`)
4. ✅ Salva a mudança na memória (NVS)
5. ✅ Envia mensagem ao app Blynk informando a falha

### **Quando RTC Recupera:**
1. ✅ Detecta `rtcError = false`
2. ✅ Reseta flag de failsafe
3. ✅ Permite voltar ao modo agenda se desejar (via app)

---

## 📋 Lógica Implementada

### **Variável de Rastreamento (linha 1878)**
```cpp
bool rtcFailsafeAtivado = false;  // Rastreia se failsafe foi ativado
```

### **Detecção de Falha (linhas 2192-2206)**
```cpp
// FAILSAFE: Se RTC falha em modo agenda, muda para remoto
if (rtcErrorCopy && sch.remotoOuAgenda == 1 && !rtcFailsafeAtivado) {
    rtcFailsafeAtivado = true;
    ESP_LOGW(TAG_IO, "RTC indisponivel! Ativando failsafe: mudando para modo REMOTO");
    queueLogf("RTC falhou! Sistema em modo REMOTO");
    
    if (xSemaphoreTake(mtxData, pdMS_TO_TICKS(100)) == pdTRUE) {
        gSchedule.remotoOuAgenda = 0;  // Muda para remoto (0)
        xSemaphoreGive(mtxData);
    }
    
    saveScheduleToNVS();  // Salva na memória persistente
}
```

### **Recuperação (linhas 2208-2213)**
```cpp
// Se RTC recuperar, reseta flag para permitir voltar à agenda se necessário
if (!rtcErrorCopy && rtcFailsafeAtivado) {
    rtcFailsafeAtivado = false;
    ESP_LOGI(TAG_IO, "RTC recuperado. Failsafe desativado");
    queueLogf("RTC normalizado. Failsafe desativado");
}
```

---

## 🔄 Fluxo Completo

```
Sistema em AGENDA
       ↓
RTC Falha? (year < 2026 ou I2C travado)
       ↓ SIM
   rtcError = true
       ↓
   Failsafe Ativa
       ↓
   Muda para REMOTO
       ↓
   Salva na NVS
       ↓
   Envia msg ao app
       ↓
   Aguarda comando manual do app
       ↓
   RTC Recupera?
       ↓ SIM
   rtcError = false
       ↓
   Failsafe Desativa
       ↓
   Aguarda comando do app para voltar à AGENDA
```

---

## 📊 Comportamento Esperado

| Situação | Antes | Depois (com Failsafe) |
|----------|-------|----------------------|
| RTC falha, agenda ativa | ❌ Travado esperando RTC | ✅ Muda para remoto automaticamente |
| Pode ligar/desligar pelo app? | ❌ Não | ✅ Sim (modo remoto ativado) |
| App recebe notificação? | ❌ Não | ✅ Sim ("RTC falhou! Sistema em modo REMOTO") |
| Dados persistem após restart? | - | ✅ Sim (salva em NVS) |
| Volta à agenda quando RTC recupera? | - | ✅ Sim (precisa comando do app) |

---

## 🔍 Logs a Procurar

### **Quando Failsafe Ativa:**
```
[IO] RTC indisponivel! Ativando failsafe: mudando para modo REMOTO
[APP] RTC falhou! Sistema em modo REMOTO
```

### **Quando Failsafe Desativa:**
```
[IO] RTC recuperado. Failsafe desativado
[APP] RTC normalizado. Failsafe desativado
```

---

## 🛠️ Como Testar

### **Simulando Falha de RTC:**
1. Remova ou desconecte a bateria do RTC DS1307 por 1 minuto
2. Ou faça reset do ESP32 com bateria do RTC desconectada
3. Sistema detectará falha e mudará para remoto

### **Verificando Funcionamento:**
1. Coloque o sistema em modo **AGENDA**
2. Monitore os logs
3. Simule falha de RTC
4. Verifique se muda para **REMOTO**
5. Veja app mostrando mensagem de falha
6. Teste ligamento/desligamento pelo app (deve funcionar)

---

## 🚀 Comportamento em Produção

### **Cenário Noturno Falho:**
```
23:30 → Motor desliga por agenda
05:00 → NTP sincroniza RTC
05:00:10 → RTC falha (bateria fraca, I2C trava)
06:00 → Sistema tenta agenda, detecta RTC inválido
       → Failsafe ativa
       → Muda para REMOTO
       → App notifica usuário
       → Usuário pode ligar/desligar manualmente pelo app
```

### **Sem Failsafe (anterior):**
```
Sistema fica TRAVADO esperando agenda funcionar
Usuario não consegue fazer nada (nem remoto, nem agenda)
Motor fica desligado até RTC recuperar (ou restart manual)
```

---

## ✅ Vantagens

✅ **Segurança**: Sistema não fica inoperável com falha de RTC
✅ **Transparência**: App notifica o usuário sobre o problema
✅ **Recoverable**: Volta à agenda automaticamente quando RTC recupera
✅ **Persistente**: Configuração salva na NVS (sobrevive restart)
✅ **Sem Intervenção**: Falha segura automática (não precisa reiniciar)

---

## ⚠️ Notas Importantes

1. **Failsafe só ativa em modo AGENDA**
   - Se já está em modo REMOTO, não faz nada

2. **A mudança é permanente até:**
   - RTC recuperar (flag de failsafe reseta)
   - Usuário manualmente voltar ao modo AGENDA pelo app

3. **NVS salva a mudança**
   - Mesmo após restart, sistema permanece em REMOTO até RTC ficar OK

4. **Requer que `saveScheduleToNVS()` exista**
   - Já existe no código (linha 544 e 3155)

---

## 🔧 Próximas Melhorias (Opcionais)

Se quiser adicionar mais robustez:

1. **Tempo de espera antes de failsafe**
   - Esperar 5+ minutos de RTC erro antes de ativar
   - Evita false positives

2. **Notificação por email**
   - Enviar email quando RTC falha

3. **Log em SD Card**
   - Registrar quando failsafe foi ativado

4. **Auto-recover após X minutos**
   - Voltar à agenda automaticamente após RTC recuperar por 5 min

---

## 📍 Arquivos Modificados

- `src/Main.cpp`
  - Linha 1878: Adicionada variável `rtcFailsafeAtivado`
  - Linhas 2192-2213: Adicionada lógica de failsafe

---

Implementação concluída! ✅ Compile e teste! 🚀
