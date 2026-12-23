/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.c
  * @brief          : Main program body
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2026 STMicroelectronics.
  * All rights reserved.
  *
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  *
  ******************************************************************************
  */
/* USER CODE END Header */
/* Includes ------------------------------------------------------------------*/
#include "main.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */

#include <string.h>

/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */

/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */

/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/

DAC_HandleTypeDef hdac1;

DMA_HandleTypeDef handle_GPDMA1_Channel0;

OSPI_HandleTypeDef hospi1;

TIM_HandleTypeDef htim6;

/* USER CODE BEGIN PV */

volatile uint32_t jedec_id = 0xFFFFFFFF;
volatile uint32_t flash_test_status = 0;

volatile uint8_t upload_data[4096]
    __attribute__((aligned(4)));

volatile uint32_t upload_address = 0;
volatile uint32_t upload_command = 0;
volatile uint32_t upload_status = 0;

#define AUDIO_HALF_SIZE 4096
#define AUDIO_VOLUME_DIV 128

static uint32_t audio_buffer[AUDIO_HALF_SIZE * 2];
static uint8_t pcm_buffer[AUDIO_HALF_SIZE * 2];

static volatile uint32_t dma_halves_done = 0;
static volatile uint32_t dma_error = 0;

static DMA_NodeTypeDef audio_node;
static DMA_QListTypeDef audio_queue;

volatile uint32_t playback_status = 0;


volatile uint32_t audio_debug[8] = {0};

/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
static void MX_GPIO_Init(void);
static void MX_GPDMA1_Init(void);
static void MX_OCTOSPI1_Init(void);
static void MX_TIM6_Init(void);
static void MX_DAC1_Init(void);
/* USER CODE BEGIN PFP */

static HAL_StatusTypeDef Audio_FillHalf(
    uint32_t half,
    uint32_t *address,
    uint32_t *remaining);

/* USER CODE END PFP */

/* Private user code ---------------------------------------------------------*/
/* USER CODE BEGIN 0 */

static HAL_StatusTypeDef Flash_Command(
    uint8_t instruction,
    uint8_t use_address,
    uint32_t address,
    uint32_t length)
{
    OSPI_RegularCmdTypeDef cmd = {0};

    cmd.OperationType = HAL_OSPI_OPTYPE_COMMON_CFG;
    cmd.FlashId = HAL_OSPI_FLASH_ID_1;

    cmd.Instruction = instruction;
    cmd.InstructionMode = HAL_OSPI_INSTRUCTION_1_LINE;
    cmd.InstructionSize = HAL_OSPI_INSTRUCTION_8_BITS;
    cmd.InstructionDtrMode = HAL_OSPI_INSTRUCTION_DTR_DISABLE;

    cmd.Address = address;
    cmd.AddressMode = use_address ?
        HAL_OSPI_ADDRESS_1_LINE : HAL_OSPI_ADDRESS_NONE;
    cmd.AddressSize = HAL_OSPI_ADDRESS_24_BITS;
    cmd.AddressDtrMode = HAL_OSPI_ADDRESS_DTR_DISABLE;

    cmd.AlternateBytesMode = HAL_OSPI_ALTERNATE_BYTES_NONE;

    cmd.DataMode = length ?
        HAL_OSPI_DATA_1_LINE : HAL_OSPI_DATA_NONE;
    cmd.DataDtrMode = HAL_OSPI_DATA_DTR_DISABLE;
    cmd.NbData = length;

    cmd.DummyCycles = 0;
    cmd.DQSMode = HAL_OSPI_DQS_DISABLE;
    cmd.SIOOMode = HAL_OSPI_SIOO_INST_EVERY_CMD;

    return HAL_OSPI_Command(&hospi1, &cmd, 1000);
}

static HAL_StatusTypeDef Flash_WaitReady(void)
{
    uint8_t status;
    uint32_t start = HAL_GetTick();

    do
    {
        if (Flash_Command(0x05, 0, 0, 1) != HAL_OK)
            return HAL_ERROR;

        if (HAL_OSPI_Receive(&hospi1, &status, 1000) != HAL_OK)
            return HAL_ERROR;

        if (!(status & 0x01))
            return HAL_OK;

        HAL_Delay(1);

    } while (HAL_GetTick() - start < 2000);

    return HAL_TIMEOUT;
}

static uint32_t Flash_Test(void)
{
    uint32_t address = 0xFFF000;

    uint8_t tx[8] = {
        0x12, 0x34, 0x56, 0x78,
        0xAB, 0xCD, 0xEF, 0x90
    };

    uint8_t rx[8] = {0};

    // Wait until flash is ready
    if (Flash_WaitReady() != HAL_OK)
        return 0xE1;

    // Enable writing
    if (Flash_Command(0x06, 0, 0, 0) != HAL_OK)
        return 0xE2;

    // Erase 4 KiB sector
    if (Flash_Command(0x20, 1, address, 0) != HAL_OK)
        return 0xE3;

    if (Flash_WaitReady() != HAL_OK)
        return 0xE4;

    // Verify erased bytes
    if (Flash_Command(0x03, 1, address, sizeof(rx)) != HAL_OK)
        return 0xE5;

    if (HAL_OSPI_Receive(&hospi1, rx, 1000) != HAL_OK)
        return 0xE5;

    for (int i = 0; i < sizeof(rx); i++)
    {
        if (rx[i] != 0xFF)
            return 0xE6;
    }

    // Enable writing again
    if (Flash_Command(0x06, 0, 0, 0) != HAL_OK)
        return 0xE7;

    // Program data
    if (Flash_Command(0x02, 1, address, sizeof(tx)) != HAL_OK)
        return 0xE8;

    if (HAL_OSPI_Transmit(&hospi1, tx, 1000) != HAL_OK)
        return 0xE8;

    if (Flash_WaitReady() != HAL_OK)
        return 0xE9;

    // Read data back
    if (Flash_Command(0x03, 1, address, sizeof(rx)) != HAL_OK)
        return 0xEA;

    if (HAL_OSPI_Receive(&hospi1, rx, 1000) != HAL_OK)
        return 0xEA;

    // Verify data matches
    for (int i = 0; i < sizeof(tx); i++)
    {
        if (tx[i] != rx[i])
            return 0xEB;
    }

    return 0x600D;
}

static uint32_t Flash_UploadSector(uint32_t address)
{
    uint8_t tx[256];
    uint8_t rx[256];

    // Validate sector address
    if (address >= 0x1000000 || address % 4096 != 0)
        return 0xE1;

    // Erase sector
    if (Flash_WaitReady() != HAL_OK ||
        Flash_Command(0x06, 0, 0, 0) != HAL_OK ||
        Flash_Command(0x20, 1, address, 0) != HAL_OK ||
        Flash_WaitReady() != HAL_OK)
        return 0xE2;

    // Program sector in 256-byte pages
    for (uint32_t offset = 0; offset < 4096; offset += 256)
    {
        for (uint32_t i = 0; i < 256; i++)
            tx[i] = upload_data[offset + i];

        if (Flash_Command(0x06, 0, 0, 0) != HAL_OK ||
            Flash_Command(0x02, 1, address + offset, 256) != HAL_OK ||
            HAL_OSPI_Transmit(&hospi1, tx, 1000) != HAL_OK ||
            Flash_WaitReady() != HAL_OK)
            return 0xE3;

        // Read written page back
        if (Flash_Command(0x03, 1, address + offset, 256) != HAL_OK ||
            HAL_OSPI_Receive(&hospi1, rx, 1000) != HAL_OK)
            return 0xE4;

        // Verify every byte
        for (uint32_t i = 0; i < 256; i++)
        {
            if (tx[i] != rx[i])
                return 0xE5;
        }
    }

    return 0x600D;
}

static HAL_StatusTypeDef Wav_Read(
    uint32_t address, uint8_t *buffer, uint32_t length)
{
    while (length > 0)
    {
        uint32_t chunk = length > 4096 ? 4096 : length;

        if (Flash_Command(0x03, 1, address, chunk) != HAL_OK)
            return HAL_ERROR;

        if (HAL_OSPI_Receive(&hospi1, buffer, 1000) != HAL_OK)
            return HAL_ERROR;

        address += chunk;
        buffer += chunk;
        length -= chunk;
    }

    return HAL_OK;
}

static uint32_t ReadLE32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint16_t ReadLE16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t Play_PCM_Stream(
    uint32_t address, uint32_t data_size)
{
    uint32_t remaining = data_size;

    uint32_t total_samples = data_size / 2;

    uint32_t total_halves =
        (total_samples + AUDIO_HALF_SIZE) / AUDIO_HALF_SIZE;

    // Prepare both buffer halves
    if (Audio_FillHalf(0, &address, &remaining) != HAL_OK ||
        Audio_FillHalf(1, &address, &remaining) != HAL_OK)
        return 0xE1;

    // Calculate timer frequency
    RCC_ClkInitTypeDef clocks;
    uint32_t latency;

    HAL_RCC_GetClockConfig(&clocks, &latency);

    uint32_t timer_clock = HAL_RCC_GetPCLK1Freq();

    if (clocks.APB1CLKDivider != RCC_HCLK_DIV1)
        timer_clock *= 2;

    uint32_t period =
        (timer_clock + 11025) / 22050 - 1;

    audio_debug[4] = SystemCoreClock;
    audio_debug[5] = timer_clock;
    audio_debug[6] = period;

    __HAL_TIM_SET_PRESCALER(&htim6, 0);
    __HAL_TIM_SET_AUTORELOAD(&htim6, period);
    __HAL_TIM_SET_COUNTER(&htim6, 0);

    // Initialize DAC to silence
    HAL_DAC_SetValue(&hdac1, DAC_CHANNEL_1,
                     DAC_ALIGN_12B_R, 2048);

    if (HAL_DAC_Start(&hdac1, DAC_CHANNEL_1) != HAL_OK)
        return 0xE5;

    htim6.Instance->EGR = TIM_EGR_UG;

    __HAL_TIM_CLEAR_FLAG(&htim6, TIM_FLAG_UPDATE);

    HAL_Delay(20);

    dma_halves_done = 0;
    dma_error = 0;

    if (HAL_DAC_Start_DMA(
            &hdac1,
            DAC_CHANNEL_1,
            audio_buffer,
            AUDIO_HALF_SIZE * 2,
            DAC_ALIGN_12B_R) != HAL_OK)
        return 0xE5;

    // Enable the amplifier
    HAL_GPIO_WritePin(GPIOA, GPIO_PIN_5, GPIO_PIN_SET);
    HAL_Delay(20);

    uint32_t result = 0x600D;
    uint32_t serviced = 0;
    uint32_t last_update = HAL_GetTick();

    audio_debug[7] = HAL_GetTick();

    if (HAL_TIM_Base_Start(&htim6) != HAL_OK)
    {
        HAL_DAC_Stop_DMA(&hdac1, DAC_CHANNEL_1);
        HAL_GPIO_WritePin(GPIOA, GPIO_PIN_5, GPIO_PIN_RESET);
        return 0xE5;
    }

    while (serviced < total_halves)
    {
        if (dma_error)
        {
            result = 0xE6;
            break;
        }

        uint32_t done = dma_halves_done;

        if (done == serviced)
        {
            if (HAL_GetTick() - last_update > 500)
            {
                result = 0xE6;
                break;
            }

            continue;
        }

        // Check whether we missed a refill deadline
        if (done - serviced > 1)
        {
            result = 0xE7;
            audio_debug[3] = 1;
            break;
        }

        if (done >= total_halves)
            break;

        // Refill the half which has finished playing
        uint32_t refill_start = HAL_GetTick();

        if (Audio_FillHalf(serviced % 2,
                           &address, &remaining) != HAL_OK)
        {
            result = 0xE1;
            break;
        }

        audio_debug[2] = HAL_GetTick() - refill_start;

        if (dma_halves_done != done)
        {
            audio_debug[3] = 2;
            result = 0xE7;
            break;
        }

        serviced = done;
        last_update = HAL_GetTick();
    }

    // Stop playback and mute amplifier
    HAL_TIM_Base_Stop(&htim6);

    HAL_GPIO_WritePin(GPIOA, GPIO_PIN_5, GPIO_PIN_RESET);

    HAL_DAC_Stop_DMA(&hdac1, DAC_CHANNEL_1);

    return result;
}

static uint32_t Play_WAV(void)
{
    uint8_t header[16];

    uint32_t data_address = 0;
    uint32_t data_size = 0;
    uint8_t format_valid = 0;

    // Read file size and RIFF header
    if (Wav_Read(0, header, 16) != HAL_OK)
        return 0xE1;

    uint32_t file_size = ReadLE32(header);

    if (file_size < 12 || file_size > 0xFFFFFC ||
        memcmp(header + 4, "RIFF", 4) != 0 ||
        memcmp(header + 12, "WAVE", 4) != 0)
        return 0xE2;

    uint32_t end = file_size + 4;

    // Locate WAV chunks
    for (uint32_t pos = 16; pos + 8 <= end;)
    {
        if (Wav_Read(pos, header, 8) != HAL_OK)
            return 0xE1;

        uint32_t size = ReadLE32(header + 4);

        if (size > end - pos - 8)
            return 0xE2;

        if (memcmp(header, "fmt ", 4) == 0)
        {
            if (size < 16)
                return 0xE3;

            if (Wav_Read(pos + 8, header, 16) != HAL_OK)
                return 0xE1;

            if (ReadLE16(header) != 1 ||
                ReadLE16(header + 2) != 1 ||
                ReadLE32(header + 4) != 22050 ||
                ReadLE16(header + 14) != 16)
                return 0xE3;

            format_valid = 1;
        }
        else if (memcmp(header, "data", 4) == 0)
        {
            data_address = pos + 8;
            data_size = size;
        }

        if (format_valid && data_address != 0)
            break;

        pos += 8 + size + (size & 1);
    }

    if (!format_valid || data_size == 0 || data_size % 2)
        return 0xE4;

    return Play_PCM_Stream(data_address, data_size);
}

static uint32_t Audio_DMA_Init(void)
{
    DMA_NodeConfTypeDef node = {0};

    node.NodeType = DMA_GPDMA_LINEAR_NODE;

    node.Init.Request = GPDMA1_REQUEST_DAC1_CH1;
    node.Init.BlkHWRequest = DMA_BREQ_SINGLE_BURST;
    node.Init.Direction = DMA_MEMORY_TO_PERIPH;

    node.Init.SrcInc = DMA_SINC_INCREMENTED;
    node.Init.DestInc = DMA_DINC_FIXED;

    node.Init.SrcDataWidth = DMA_SRC_DATAWIDTH_WORD;
    node.Init.DestDataWidth = DMA_DEST_DATAWIDTH_WORD;

    node.Init.SrcBurstLength = 1;
    node.Init.DestBurstLength = 1;

    node.Init.TransferAllocatedPort =
        DMA_SRC_ALLOCATED_PORT0 |
        DMA_DEST_ALLOCATED_PORT0;

    node.Init.TransferEventMode = DMA_TCEM_BLOCK_TRANSFER;
    node.Init.Mode = DMA_NORMAL;

    node.TriggerConfig.TriggerPolarity =
        DMA_TRIG_POLARITY_MASKED;

    node.DataHandlingConfig.DataExchange =
        DMA_EXCHANGE_NONE;

    node.DataHandlingConfig.DataAlignment =
        DMA_DATA_RIGHTALIGN_ZEROPADDED;

    if (HAL_DMAEx_List_BuildNode(&node, &audio_node) != HAL_OK)
        return 0xD1;

    if (HAL_DMAEx_List_InsertNode_Tail(
            &audio_queue, &audio_node) != HAL_OK)
        return 0xD2;

    if (HAL_DMAEx_List_SetCircularMode(&audio_queue) != HAL_OK)
        return 0xD3;

    if (HAL_DMAEx_List_LinkQ(
            &handle_GPDMA1_Channel0, &audio_queue) != HAL_OK)
        return 0xD4;

    __HAL_LINKDMA(&hdac1, DMA_Handle1, handle_GPDMA1_Channel0);

    return HAL_OK;
}

void HAL_DAC_ConvHalfCpltCallbackCh1(DAC_HandleTypeDef *hdac)
{
    if (hdac->Instance == DAC1)
    {
        if (dma_halves_done < 2)
            audio_debug[dma_halves_done] = HAL_GetTick();

        dma_halves_done++;
    }
}

void HAL_DAC_ConvCpltCallbackCh1(DAC_HandleTypeDef *hdac)
{
    if (hdac->Instance == DAC1)
    {
        if (dma_halves_done < 2)
            audio_debug[dma_halves_done] = HAL_GetTick();

        dma_halves_done++;
    }
}

void HAL_DAC_ErrorCallbackCh1(DAC_HandleTypeDef *hdac)
{
    dma_error = 1;
}

void HAL_DAC_DMAUnderrunCallbackCh1(DAC_HandleTypeDef *hdac)
{
    dma_error = 1;
}

static HAL_StatusTypeDef Audio_FillHalf(
    uint32_t half,
    uint32_t *address,
    uint32_t *remaining)
{
    uint32_t samples = *remaining / 2;

    if (samples > AUDIO_HALF_SIZE)
        samples = AUDIO_HALF_SIZE;

    if (samples > 0)
    {
        if (Wav_Read(*address, pcm_buffer, samples * 2) != HAL_OK)
            return HAL_ERROR;
    }

    uint32_t offset = half * AUDIO_HALF_SIZE;

    for (uint32_t i = 0; i < samples; i++)
    {
        int32_t sample =
            (int16_t)ReadLE16(&pcm_buffer[i * 2]);

        audio_buffer[offset + i] =
            2048 + sample / AUDIO_VOLUME_DIV;
    }

    // Fill unused samples with silence
    for (uint32_t i = samples; i < AUDIO_HALF_SIZE; i++)
    {
        audio_buffer[offset + i] = 2048;
    }

    *address += samples * 2;
    *remaining -= samples * 2;

    return HAL_OK;
}

/* USER CODE END 0 */

/**
  * @brief  The application entry point.
  * @retval int
  */
int main(void)
{

  /* USER CODE BEGIN 1 */
	const uint16_t led_pins[] = {
	    GPIO_PIN_5,
		GPIO_PIN_6,
		GPIO_PIN_7,
		GPIO_PIN_8,
	    GPIO_PIN_9,
	    GPIO_PIN_10,
	    GPIO_PIN_12,
	    GPIO_PIN_13,
	    GPIO_PIN_14,
	    GPIO_PIN_15
	};

	uint16_t led_mask = GPIO_PIN_5  | GPIO_PIN_6  |
	                    GPIO_PIN_7  | GPIO_PIN_8  |
	                    GPIO_PIN_9  | GPIO_PIN_10 |
	                    GPIO_PIN_12 | GPIO_PIN_13 |
	                    GPIO_PIN_14 | GPIO_PIN_15;

	__HAL_RCC_GPIOB_CLK_ENABLE();

	HAL_GPIO_WritePin(GPIOB, led_mask, GPIO_PIN_SET);

	GPIO_InitTypeDef gpio = {0};
	gpio.Pin = led_mask;
	gpio.Mode = GPIO_MODE_OUTPUT_PP;
	gpio.Pull = GPIO_NOPULL;
	gpio.Speed = GPIO_SPEED_FREQ_LOW;

	HAL_GPIO_Init(GPIOB, &gpio);
  /* USER CODE END 1 */

  /* MCU Configuration--------------------------------------------------------*/

  /* Reset of all peripherals, Initializes the Flash interface and the Systick. */
  HAL_Init();

  /* USER CODE BEGIN Init */

  /* USER CODE END Init */

  /* Configure the system clock */
  SystemClock_Config();

  /* USER CODE BEGIN SysInit */

  /* USER CODE END SysInit */

  /* Initialize all configured peripherals */
  MX_GPIO_Init();
  MX_GPDMA1_Init();
  MX_OCTOSPI1_Init();
  MX_TIM6_Init();
  MX_DAC1_Init();
  /* USER CODE BEGIN 2 */

  uint8_t id[3] = {0};

  OSPI_RegularCmdTypeDef cmd = {0};

  cmd.OperationType = HAL_OSPI_OPTYPE_COMMON_CFG;
  cmd.FlashId = HAL_OSPI_FLASH_ID_1;
  cmd.Instruction = 0x9F;
  cmd.InstructionMode = HAL_OSPI_INSTRUCTION_1_LINE;
  cmd.InstructionSize = HAL_OSPI_INSTRUCTION_8_BITS;
  cmd.InstructionDtrMode = HAL_OSPI_INSTRUCTION_DTR_DISABLE;
  cmd.AddressMode = HAL_OSPI_ADDRESS_NONE;
  cmd.AlternateBytesMode = HAL_OSPI_ALTERNATE_BYTES_NONE;
  cmd.DataMode = HAL_OSPI_DATA_1_LINE;
  cmd.DataDtrMode = HAL_OSPI_DATA_DTR_DISABLE;
  cmd.NbData = 3;
  cmd.DummyCycles = 0;
  cmd.DQSMode = HAL_OSPI_DQS_DISABLE;
  cmd.SIOOMode = HAL_OSPI_SIOO_INST_EVERY_CMD;

  if (HAL_OSPI_Command(&hospi1, &cmd, 1000) == HAL_OK)
  {
      if (HAL_OSPI_Receive(&hospi1, id, 1000) == HAL_OK)
      {
          jedec_id = ((uint32_t)id[0] << 16) |
                     ((uint32_t)id[1] << 8) |
                     id[2];
      }
  }

  playback_status = Audio_DMA_Init();

  if (playback_status == HAL_OK)
  {
      playback_status = Play_WAV();
  }

  upload_status = 0xA11D;

  /* USER CODE END 2 */

  /* Infinite loop */
  /* USER CODE BEGIN WHILE */
  while (1)
  {
    /* USER CODE END WHILE */

    /* USER CODE BEGIN 3 */
	  if (upload_command == 1)
	      {
	          upload_status = 0xB055;
	          upload_command = 0;

	          upload_status = Flash_UploadSector(upload_address);
	      }

	      HAL_Delay(1);
  }
  /* USER CODE END 3 */
}

/**
  * @brief System Clock Configuration
  * @retval None
  */
void SystemClock_Config(void)
{
  RCC_OscInitTypeDef RCC_OscInitStruct = {0};
  RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

  /** Configure the main internal regulator output voltage
  */
  if (HAL_PWREx_ControlVoltageScaling(PWR_REGULATOR_VOLTAGE_SCALE4) != HAL_OK)
  {
    Error_Handler();
  }

  /** Initializes the CPU, AHB and APB buses clocks
  */
  RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSI|RCC_OSCILLATORTYPE_LSI
                              |RCC_OSCILLATORTYPE_MSI;
  RCC_OscInitStruct.HSIState = RCC_HSI_ON;
  RCC_OscInitStruct.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;
  RCC_OscInitStruct.LSIState = RCC_LSI_ON;
  RCC_OscInitStruct.MSIState = RCC_MSI_ON;
  RCC_OscInitStruct.MSICalibrationValue = RCC_MSICALIBRATION_DEFAULT;
  RCC_OscInitStruct.MSIClockRange = RCC_MSIRANGE_4;
  RCC_OscInitStruct.LSIDiv = RCC_LSI_DIV1;
  RCC_OscInitStruct.PLL.PLLState = RCC_PLL_NONE;
  if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
  {
    Error_Handler();
  }

  /** Initializes the CPU, AHB and APB buses clocks
  */
  RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK|RCC_CLOCKTYPE_SYSCLK
                              |RCC_CLOCKTYPE_PCLK1|RCC_CLOCKTYPE_PCLK2
                              |RCC_CLOCKTYPE_PCLK3;
  RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_MSI;
  RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;
  RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV1;
  RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV1;
  RCC_ClkInitStruct.APB3CLKDivider = RCC_HCLK_DIV1;

  if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_0) != HAL_OK)
  {
    Error_Handler();
  }
}

/**
  * @brief DAC1 Initialization Function
  * @param None
  * @retval None
  */
static void MX_DAC1_Init(void)
{

  /* USER CODE BEGIN DAC1_Init 0 */

  /* USER CODE END DAC1_Init 0 */

  DAC_ChannelConfTypeDef sConfig = {0};
  DAC_AutonomousModeConfTypeDef sAutonomousMode = {0};

  /* USER CODE BEGIN DAC1_Init 1 */

  /* USER CODE END DAC1_Init 1 */

  /** DAC Initialization
  */
  hdac1.Instance = DAC1;
  if (HAL_DAC_Init(&hdac1) != HAL_OK)
  {
    Error_Handler();
  }

  /** DAC channel OUT1 config
  */
  sConfig.DAC_HighFrequency = DAC_HIGH_FREQUENCY_INTERFACE_MODE_DISABLE;
  sConfig.DAC_DMADoubleDataMode = DISABLE;
  sConfig.DAC_SignedFormat = DISABLE;
  sConfig.DAC_SampleAndHold = DAC_SAMPLEANDHOLD_DISABLE;
  sConfig.DAC_Trigger = DAC_TRIGGER_T6_TRGO;
  sConfig.DAC_OutputBuffer = DAC_OUTPUTBUFFER_ENABLE;
  sConfig.DAC_ConnectOnChipPeripheral = DAC_CHIPCONNECT_EXTERNAL;
  sConfig.DAC_UserTrimming = DAC_TRIMMING_FACTORY;
  if (HAL_DAC_ConfigChannel(&hdac1, &sConfig, DAC_CHANNEL_1) != HAL_OK)
  {
    Error_Handler();
  }

  /** Configure Autonomous Mode
  */
  sAutonomousMode.AutonomousModeState = DAC_AUTONOMOUS_MODE_DISABLE;
  if (HAL_DACEx_SetConfigAutonomousMode(&hdac1, &sAutonomousMode) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN DAC1_Init 2 */

  /* USER CODE END DAC1_Init 2 */

}

/**
  * @brief GPDMA1 Initialization Function
  * @param None
  * @retval None
  */
static void MX_GPDMA1_Init(void)
{

  /* USER CODE BEGIN GPDMA1_Init 0 */

  /* USER CODE END GPDMA1_Init 0 */

  /* Peripheral clock enable */
  __HAL_RCC_GPDMA1_CLK_ENABLE();

  /* GPDMA1 interrupt Init */
    HAL_NVIC_SetPriority(GPDMA1_Channel0_IRQn, 0, 0);
    HAL_NVIC_EnableIRQ(GPDMA1_Channel0_IRQn);

  /* USER CODE BEGIN GPDMA1_Init 1 */

  /* USER CODE END GPDMA1_Init 1 */
  handle_GPDMA1_Channel0.Instance = GPDMA1_Channel0;
  handle_GPDMA1_Channel0.InitLinkedList.Priority = DMA_LOW_PRIORITY_LOW_WEIGHT;
  handle_GPDMA1_Channel0.InitLinkedList.LinkStepMode = DMA_LSM_FULL_EXECUTION;
  handle_GPDMA1_Channel0.InitLinkedList.LinkAllocatedPort = DMA_LINK_ALLOCATED_PORT1;
  handle_GPDMA1_Channel0.InitLinkedList.TransferEventMode = DMA_TCEM_LAST_LL_ITEM_TRANSFER;
  handle_GPDMA1_Channel0.InitLinkedList.LinkedListMode = DMA_LINKEDLIST_CIRCULAR;
  if (HAL_DMAEx_List_Init(&handle_GPDMA1_Channel0) != HAL_OK)
  {
    Error_Handler();
  }
  if (HAL_DMA_ConfigChannelAttributes(&handle_GPDMA1_Channel0, DMA_CHANNEL_NPRIV) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN GPDMA1_Init 2 */

  /* USER CODE END GPDMA1_Init 2 */

}

/**
  * @brief OCTOSPI1 Initialization Function
  * @param None
  * @retval None
  */
static void MX_OCTOSPI1_Init(void)
{

  /* USER CODE BEGIN OCTOSPI1_Init 0 */

  /* USER CODE END OCTOSPI1_Init 0 */

  /* USER CODE BEGIN OCTOSPI1_Init 1 */

  /* USER CODE END OCTOSPI1_Init 1 */
  /* OCTOSPI1 parameter configuration*/
  hospi1.Instance = OCTOSPI1;
  hospi1.Init.FifoThreshold = 1;
  hospi1.Init.DualQuad = HAL_OSPI_DUALQUAD_DISABLE;
  hospi1.Init.MemoryType = HAL_OSPI_MEMTYPE_MICRON;
  hospi1.Init.DeviceSize = 32;
  hospi1.Init.ChipSelectHighTime = 1;
  hospi1.Init.FreeRunningClock = HAL_OSPI_FREERUNCLK_DISABLE;
  hospi1.Init.ClockMode = HAL_OSPI_CLOCK_MODE_0;
  hospi1.Init.WrapSize = HAL_OSPI_WRAP_NOT_SUPPORTED;
  hospi1.Init.ClockPrescaler = 1;
  hospi1.Init.SampleShifting = HAL_OSPI_SAMPLE_SHIFTING_NONE;
  hospi1.Init.DelayHoldQuarterCycle = HAL_OSPI_DHQC_DISABLE;
  hospi1.Init.ChipSelectBoundary = 0;
  hospi1.Init.MaxTran = 0;
  hospi1.Init.Refresh = 0;
  if (HAL_OSPI_Init(&hospi1) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN OCTOSPI1_Init 2 */

  /* USER CODE END OCTOSPI1_Init 2 */

}

/**
  * @brief TIM6 Initialization Function
  * @param None
  * @retval None
  */
static void MX_TIM6_Init(void)
{

  /* USER CODE BEGIN TIM6_Init 0 */

  /* USER CODE END TIM6_Init 0 */

  TIM_MasterConfigTypeDef sMasterConfig = {0};

  /* USER CODE BEGIN TIM6_Init 1 */

  /* USER CODE END TIM6_Init 1 */
  htim6.Instance = TIM6;
  htim6.Init.Prescaler = 0;
  htim6.Init.CounterMode = TIM_COUNTERMODE_UP;
  htim6.Init.Period = 1000;
  htim6.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_DISABLE;
  if (HAL_TIM_Base_Init(&htim6) != HAL_OK)
  {
    Error_Handler();
  }
  sMasterConfig.MasterOutputTrigger = TIM_TRGO_UPDATE;
  sMasterConfig.MasterSlaveMode = TIM_MASTERSLAVEMODE_DISABLE;
  if (HAL_TIMEx_MasterConfigSynchronization(&htim6, &sMasterConfig) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN TIM6_Init 2 */

  /* USER CODE END TIM6_Init 2 */

}

/**
  * @brief GPIO Initialization Function
  * @param None
  * @retval None
  */
static void MX_GPIO_Init(void)
{
  GPIO_InitTypeDef GPIO_InitStruct = {0};
  /* USER CODE BEGIN MX_GPIO_Init_1 */

  /* USER CODE END MX_GPIO_Init_1 */

  /* GPIO Ports Clock Enable */
  __HAL_RCC_GPIOA_CLK_ENABLE();
  __HAL_RCC_GPIOB_CLK_ENABLE();

  /*Configure GPIO pin Output Level */
  HAL_GPIO_WritePin(GPIOA, GPIO_PIN_5, GPIO_PIN_RESET);

  /*Configure GPIO pin Output Level */
  HAL_GPIO_WritePin(GPIOB, GPIO_PIN_10|GPIO_PIN_12|GPIO_PIN_13|GPIO_PIN_14
                          |GPIO_PIN_15|GPIO_PIN_5|GPIO_PIN_6|GPIO_PIN_7
                          |GPIO_PIN_8|GPIO_PIN_9, GPIO_PIN_RESET);

  /*Configure GPIO pin : PA5 */
  GPIO_InitStruct.Pin = GPIO_PIN_5;
  GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(GPIOA, &GPIO_InitStruct);

  /*Configure GPIO pins : PB10 PB12 PB13 PB14
                           PB15 PB5 PB6 PB7
                           PB8 PB9 */
  GPIO_InitStruct.Pin = GPIO_PIN_10|GPIO_PIN_12|GPIO_PIN_13|GPIO_PIN_14
                          |GPIO_PIN_15|GPIO_PIN_5|GPIO_PIN_6|GPIO_PIN_7
                          |GPIO_PIN_8|GPIO_PIN_9;
  GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(GPIOB, &GPIO_InitStruct);

  /* USER CODE BEGIN MX_GPIO_Init_2 */

  /* USER CODE END MX_GPIO_Init_2 */
}

/* USER CODE BEGIN 4 */

/* USER CODE END 4 */

/**
  * @brief  This function is executed in case of error occurrence.
  * @param None
  * @retval None
  */
void Error_Handler(void)
{
  /* USER CODE BEGIN Error_Handler_Debug */
  /* User can add his own implementation to report the HAL error return state */
  __disable_irq();
  while (1)
  {
  }
  /* USER CODE END Error_Handler_Debug */
}
#ifdef USE_FULL_ASSERT
/**
  * @brief  Reports the name of the source file and the source line number
  *         where the assert_param error has occurred.
  * @param  file: pointer to the source file name
  * @param  line: assert_param error line source number
  * @retval None
  */
void assert_failed(uint8_t *file, uint32_t line)
{
  /* USER CODE BEGIN 6 */
  /* User can add his own implementation to report the file name and line number,
     ex: printf("Wrong parameters value: file %s on line %d\r\n", file, line) */
  /* USER CODE END 6 */
}
#endif /* USE_FULL_ASSERT */
