// Copyright (c) Acconeer AB, 2020-2024
// All rights reserved
// This file is subject to the terms and conditions defined in the file
// 'LICENSES/license_acconeer.txt', (BSD 3-Clause License) which is part
// of this source code package.
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "acc_config.h"
#include "acc_definitions_a121.h"
#include "acc_definitions_common.h"
#include "acc_hal_definitions_a121.h"
#include "acc_hal_integration_a121.h"
#include "acc_integration.h"
#include "acc_processing.h"
#include "acc_rss_a121.h"
#include "acc_sensor.h"
#include "acc_integration_log.h"

#include "acc_version.h"

#include "acc_version.h"

/** \example example_service.c
 * @brief This is an example on how the Service API can be used
 * @n
 * The example executes as follows:
 *   - Create a configuration
 *   - Create a processing instance using the previously created configuration
 *   - Create a sensor instance
 *   - Prepare a sensor
 *   - Perform a sensor measurement and read out the data
 *   - Process the measurement
 *   - Check 'calibration_needed' indication
 *   - Destroy the sensor instance
 *   - Destroy the processing instance
 *   - Destroy the configuration
 */

#define SENSOR_ID          (1U)
#define SENSOR_TIMEOUT_MS  (1000U)
#define MAX_DATA_ENTRY_LEN (15U) // "-32000+-32000i" + zero termination
#define MAX_SWEEP_POINTS (260U)
#define WAIT_PERIOD (5.0)

FILE *fileptrBaseline;
FILE *fileptrMeasure;
struct timespec start_time;
char *logFile1 = "./output/recorded_baseline.txt";
char *logFile2 = "./output/t1_data_v12_measurement.txt";
float addObjectPeriod = 120.0f;
float measurementTime = 130.0f;

typedef struct {
	float real[MAX_SWEEP_POINTS]; // hard coded required num of frames for now, should be dynamically allocated in the future
	float imag[MAX_SWEEP_POINTS]; // hard coded required num of frames for now, should be dynamically allocated in the future
	float std_real[MAX_SWEEP_POINTS]; // hard coded required num of frames for now, should be dynamically allocated in the future
	float std_imag[MAX_SWEEP_POINTS]; // hard coded required num of frames for now, should be dynamically allocated in the future
	uint16_t phase_angle[MAX_SWEEP_POINTS];
	uint16_t sweep_length;
	uint32_t frames_collected;
	uint32_t frames_required;
	float all_frame_data_real[100U][MAX_SWEEP_POINTS]; // hard coded required num of frames for now, should be dynamically allocated in the future
	float all_frame_data_imag[100U][MAX_SWEEP_POINTS]; // hard coded required num of frames for now, should be dynamically allocated in the future	
	bool complete;

} iq_baseline_t;

static void set_config(acc_config_t *config);

static bool do_sensor_calibration_and_prepare(acc_sensor_t *sensor, acc_config_t *config, void *buffer, uint32_t buffer_size);

static void print_data(acc_int16_complex_t *data, uint16_t data_length);

static void cleanup(acc_config_t *config, acc_processing_t *processing, acc_sensor_t *sensor, void *buffer);

static void log_radar_measurements(const acc_config_t        *config,
                          acc_processing_result_t   *processing_result,
                          acc_processing_metadata_t *processing_metadata, iq_baseline_t *baseline, FILE *fileptr);

struct timespec getElapsedTime(struct timespec start, struct timespec end);	

static void record_baseline(iq_baseline_t *baseline, const acc_int16_complex_t *frame, uint16_t sweeps_per_frame);

int main(int argc, char *argv[]);


static void record_baseline(iq_baseline_t             *baseline,
                            const acc_int16_complex_t *frame,
                            uint16_t                   sweeps_per_frame)
{
	for (uint16_t i = 0; i < baseline->sweep_length; i++)
	{
		float r_sum = 0.0f;
		float i_sum = 0.0f;

		for (uint16_t s = 0; s < sweeps_per_frame; s++)
		{
			uint16_t point_offset = s * baseline->sweep_length + i;
			baseline->all_frame_data_real[baseline->frames_collected][i] = (float)frame[point_offset].real;
			baseline->all_frame_data_imag[baseline->frames_collected][i] = (float)frame[point_offset].imag;
			r_sum += (float)frame[point_offset].real;
			i_sum += (float)frame[point_offset].imag;
			
		}
		baseline->all_frame_data_real[baseline->frames_collected][i] = r_sum / (float)sweeps_per_frame;
		baseline->all_frame_data_imag[baseline->frames_collected][i] = i_sum / (float)sweeps_per_frame;
		baseline->real[i] += r_sum / (float)sweeps_per_frame;
		baseline->imag[i] += i_sum / (float)sweeps_per_frame;
		
	}

	baseline->frames_collected++;

	if (baseline->frames_collected >= baseline->frames_required)
	{
		int count = 0;
		float std_sum_real = 0.0f;
		float std_sum_imag = 0.0f;
		
		for (uint16_t i = 0; i < baseline->sweep_length; i++)
		{
			float orig_real = baseline->real[i];
			float orig_imag = baseline->imag[i];

			//calculate mean IQ point for each distance point
			baseline->real[i] /= (float)baseline->frames_required;
			baseline->imag[i] /= (float)baseline->frames_required;
			baseline->phase_angle[i] = atan2f(baseline->imag[i], baseline->real[i]);
			baseline->phase_angle[i] = (baseline->phase_angle[i] * 180) / 3.1415;
		}
		
		for (uint8_t j = 0; j < baseline->frames_required; j++)
		{
			for (uint16_t i = 0; i < baseline->sweep_length; i++)
			{
				float current_real = 0.0f;
				float current_imag = 0.0f;

				current_real = baseline->all_frame_data_real[j][i];
				current_imag = baseline->all_frame_data_imag[j][i];
				float curr_std_real_term = baseline->real[i] - current_real;
				float curr_std_imag_term = baseline->imag[i] - current_imag;
				curr_std_real_term = curr_std_real_term * curr_std_real_term;
				curr_std_imag_term = curr_std_imag_term * curr_std_imag_term;
				baseline->std_real[i] += curr_std_real_term;
				baseline->std_imag[i] += curr_std_imag_term;
			}

		}
		//calculate standard deviation for real terms
		for (uint16_t i = 0; i < baseline->sweep_length; i++) {
			baseline->std_real[i] /= baseline->frames_required;
			baseline->std_imag[i] /= baseline->frames_required;
			baseline->std_real[i] = sqrt(baseline->std_real[i]);
			baseline->std_imag[i] = sqrt(baseline->std_imag[i]);
			printf("real: %f\n imag %f\n", baseline->std_real[i], baseline->std_imag[i]);
		}


		// calculate standard deviation for imag terms
		baseline->complete = true;
		printf("standard deviation real: %f \nstandard deviation imag %f\n", std_sum_real, std_sum_imag);
		printf("Baseline Recorded, 10 seconds to add object\n");
	}
}


int main(int argc, char *argv[])
{
	(void)argc;
	(void)argv;
	acc_config_t             *config      = NULL;
	acc_processing_t         *processing  = NULL;
	acc_sensor_t             *sensor      = NULL;
	void                     *buffer      = NULL;
	uint32_t                  buffer_size = 0;
	acc_processing_metadata_t proc_meta;
	acc_processing_result_t   proc_result;
	fileptrBaseline = fopen(logFile1, "w");
	fileptrMeasure = fopen(logFile2, "w");

	struct timespec curr_time;
	

	printf("Acconeer software version %s\n", acc_version_get());

	const acc_hal_a121_t *hal = acc_hal_rss_integration_get_implementation();

	if (!acc_rss_hal_register(hal))
	{
		return EXIT_FAILURE;
	}

	config = acc_config_create();
	if (config == NULL)
	{
		printf("acc_config_create() failed\n");
		cleanup(config, processing, sensor, buffer);
		return EXIT_FAILURE;
	}

	set_config(config);

	// Print the configuration
	acc_config_log(config);

	processing = acc_processing_create(config, &proc_meta);
	if (processing == NULL)
	{
		printf("acc_processing_create() failed\n");
		cleanup(config, processing, sensor, buffer);
		return EXIT_FAILURE;
	}

	if (!acc_rss_get_buffer_size(config, &buffer_size))
	{
		printf("acc_rss_get_buffer_size() failed\n");
		cleanup(config, processing, sensor, buffer);
		return EXIT_FAILURE;
	}

	buffer = acc_integration_mem_alloc(buffer_size);
	if (buffer == NULL)
	{
		printf("buffer allocation failed\n");
		cleanup(config, processing, sensor, buffer);
		return EXIT_FAILURE;
	}

	acc_hal_integration_sensor_supply_on(SENSOR_ID);
	acc_hal_integration_sensor_enable(SENSOR_ID);

	sensor = acc_sensor_create(SENSOR_ID);
	if (sensor == NULL)
	{
		printf("acc_sensor_create() failed\n");
		cleanup(config, processing, sensor, buffer);
		return EXIT_FAILURE;
	}

	if (!do_sensor_calibration_and_prepare(sensor, config, buffer, buffer_size))
	{
		printf("do_sensor_calibration_and_prepare() failed\n");
		acc_sensor_status(sensor);
		cleanup(config, processing, sensor, buffer);
		return EXIT_FAILURE;
	}

	if (clock_gettime(CLOCK_MONOTONIC, &curr_time) != 0) {
		printf("current timestamp fail");
		return 0;
	}
	iq_baseline_t baseline = {0};
	baseline.sweep_length = 0;
	for (uint8_t i = 0; i < acc_config_num_subsweeps_get(config); i++) {
		baseline.sweep_length += acc_config_subsweep_num_points_get(config, i);
	}
	baseline.frames_required = 100U;
	baseline.complete = false;
	baseline.frames_collected = 0;
	for (uint16_t i = 0; i < baseline.sweep_length; i++) {
		baseline.real[i] = 0.0f;
		baseline.imag[i] = 0.0f;
		baseline.std_real[i] = 0.0f;
		baseline.std_imag[i] = 0.0f;
	}
	bool addPeriod = false;
	struct timespec temp;
	struct timespec elapsed = getElapsedTime(start_time, curr_time);
	double elapsedTime = (elapsed.tv_sec + (double)elapsed.tv_nsec) / 1000000000.0;
	printf("elapsed seconds: %.6f \n elapsed nanoseconds: %.6f \n", elapsed.tv_sec, (double)elapsed.tv_nsec);

	// collect measurements until baseline recording is complete
	printf("Empty Scene Required for 2 Seconds\n");
	while (!baseline.complete) {
		if (!acc_sensor_measure(sensor))
		{
			printf("acc_sensor_measure failed\n");
			acc_sensor_status(sensor);
			cleanup(config, processing, sensor, buffer);
			return EXIT_FAILURE;
		}

		if (!acc_hal_integration_wait_for_sensor_interrupt(SENSOR_ID, SENSOR_TIMEOUT_MS))
		{
			printf("Sensor interrupt timeout\n");
			acc_sensor_status(sensor);
			cleanup(config, processing, sensor, buffer);
			return EXIT_FAILURE;
		}

		if (!acc_sensor_read(sensor, buffer, buffer_size))
		{
			printf("acc_sensor_read failed\n");
			acc_sensor_status(sensor);
			cleanup(config, processing, sensor, buffer);
			return EXIT_FAILURE;
		}

		acc_processing_execute(processing, buffer, &proc_result);

		if (proc_result.calibration_needed)
		{
			printf("The current calibration is not valid for the current temperature.\n");
			printf("The sensor needs to be re-calibrated.\n");

			if (!do_sensor_calibration_and_prepare(sensor, config, buffer, buffer_size))
			{
				printf("do_sensor_calibration_and_prepare() failed\n");
				acc_sensor_status(sensor);
				cleanup(config, processing, sensor, buffer);
				return EXIT_FAILURE;
			}

			printf("The sensor was successfully re-calibrated.\n");
		}
		record_baseline(&baseline, proc_result.frame, acc_config_sweeps_per_frame_get(config));
	}

	if (clock_gettime(CLOCK_MONOTONIC, &start_time) != 0) {
		printf("start timestamp fail");
		return 0;
	}
	elapsedTime = 0;
	while (elapsedTime < measurementTime)
	{
		if (!acc_sensor_measure(sensor))
		{
			printf("acc_sensor_measure failed\n");
			acc_sensor_status(sensor);
			cleanup(config, processing, sensor, buffer);
			return EXIT_FAILURE;
		}

		if (!acc_hal_integration_wait_for_sensor_interrupt(SENSOR_ID, SENSOR_TIMEOUT_MS))
		{
			printf("Sensor interrupt timeout\n");
			acc_sensor_status(sensor);
			cleanup(config, processing, sensor, buffer);
			return EXIT_FAILURE;
		}

		if (!acc_sensor_read(sensor, buffer, buffer_size))
		{
			printf("acc_sensor_read failed\n");
			acc_sensor_status(sensor);
			cleanup(config, processing, sensor, buffer);
			return EXIT_FAILURE;
		}

		acc_processing_execute(processing, buffer, &proc_result);

		if (proc_result.calibration_needed)
		{
			printf("The current calibration is not valid for the current temperature.\n");
			printf("The sensor needs to be re-calibrated.\n");

			if (!do_sensor_calibration_and_prepare(sensor, config, buffer, buffer_size))
			{
				printf("do_sensor_calibration_and_prepare() failed\n");
				acc_sensor_status(sensor);
				cleanup(config, processing, sensor, buffer);
				return EXIT_FAILURE;
			}

			printf("The sensor was successfully re-calibrated.\n");
		}
		else
		{
			if (!(elapsedTime < addObjectPeriod)) {
				printf("measuring \n");
				log_radar_measurements(config, &proc_result, &proc_meta, &baseline, fileptrMeasure);
			}
			//print_data(proc_result.frame, proc_meta.frame_data_length);
		}
		if (clock_gettime(CLOCK_MONOTONIC, &curr_time) != 0) {
			printf("current timestamp fail");
			return 0;
		}
		elapsed = getElapsedTime(start_time, curr_time);
		elapsedTime = elapsed.tv_sec + (elapsed.tv_nsec / 1000000000.0);
		//printf("elapsed total: %.6fs \n", elapsedTime);
	}

	cleanup(config, processing, sensor, buffer);

	//printf("Application finished OK\n");

	return EXIT_SUCCESS;
}

static void set_config(acc_config_t *config)
{
	acc_config_num_subsweeps_set(config, 1);
	

	// Subsweep 0: 0.
	acc_config_subsweep_start_point_set(config, 30, 0);    // 50 * 2.5 mm = 0.075m start point
	acc_config_subsweep_step_length_set(config, 4, 0);     // 1.0 cm spacing
	acc_config_subsweep_num_points_set(config, 150, 0);     // 40 + 29*4 = 156 -> ~0.39 m
	acc_config_subsweep_profile_set(config, ACC_CONFIG_PROFILE_3, 0);
	acc_config_subsweep_hwaas_set(config, 16, 0);
	acc_config_subsweep_receiver_gain_set(config, 16, 0);
	//acc_config_subsweep_iq_imbalance_compensation_set(true);


	// Subsweep 1: 0.40 m to 1.00 m in 2.0 cm steps
	// acc_config_subsweep_start_point_set(config, 160, 1);   // 160 * 2.5 mm ≈ 0.40 m
	// acc_config_subsweep_step_length_set(config, 4, 1);     // 2.0 cm spacing
	// acc_config_subsweep_num_points_set(config, 61, 1);     // 160 + 30*8 = 400 -> 1.00 m
	// acc_config_subsweep_profile_set(config, ACC_CONFIG_PROFILE_3, 1);
	// acc_config_subsweep_hwaas_set(config, 16, 1);
	// acc_config_subsweep_receiver_gain_set(config, 16, 1);

	
	acc_config_sweeps_per_frame_set(config, 1);
	acc_config_frame_rate_set(config, 50.0f);
}

static bool do_sensor_calibration_and_prepare(acc_sensor_t *sensor, acc_config_t *config, void *buffer, uint32_t buffer_size)
{
	bool             status       = false;
	bool             cal_complete = false;
	acc_cal_result_t cal_result;
	const uint16_t   calibration_retries = 1U;

	// Random disturbances may cause the calibration to fail. At failure, retry at least once.
	for (uint16_t i = 0; !status && (i <= calibration_retries); i++)
	{
		// Reset sensor before calibration by disabling/enabling it
		acc_hal_integration_sensor_disable(SENSOR_ID);
		acc_hal_integration_sensor_enable(SENSOR_ID);

		do
		{
			status = acc_sensor_calibrate(sensor, &cal_complete, &cal_result, buffer, buffer_size);

			if (status && !cal_complete)
			{
				status = acc_hal_integration_wait_for_sensor_interrupt(SENSOR_ID, SENSOR_TIMEOUT_MS);
			}
		} while (status && !cal_complete);
	}

	if (status)
	{
		// Reset sensor after calibration by disabling/enabling it
		acc_hal_integration_sensor_disable(SENSOR_ID);
		acc_hal_integration_sensor_enable(SENSOR_ID);

		status = acc_sensor_prepare(sensor, config, &cal_result, buffer, buffer_size);
	}

	return status;
}

static void print_data(acc_int16_complex_t *data, uint16_t data_length)
{
	printf("Processed data:\n");
	char buffer[MAX_DATA_ENTRY_LEN];

	for (uint16_t i = 0; i < data_length; i++)
	{
		if ((i > 0) && ((i % 8) == 0))
		{
			printf("\n");
		}

		snprintf(buffer, sizeof(buffer), "%" PRIi16 "+%" PRIi16 "i", data[i].real, data[i].imag);

		printf("%14s ", buffer);
	}

	printf("\n");
}

static void log_radar_measurements(const acc_config_t        *config,
                                   acc_processing_result_t   *processing_result,
                                   acc_processing_metadata_t *processing_metadata,
                                   iq_baseline_t             *baseline,
								   FILE *fileptr)
{
	/* Get the iq data frame from the processing result */
	acc_int16_complex_t *frame = processing_result->frame;

	/* Get information about the frame from the sensor config */
	uint16_t        sweeps_per_frame = acc_config_sweeps_per_frame_get(config);
	uint8_t         num_subsweeps    = acc_config_num_subsweeps_get(config);
	uint16_t        sweep_length     = processing_metadata->frame_data_length / sweeps_per_frame;
	struct timespec timestamp;

	fprintf(fileptr, "BEGIN:Distance(m), [Frame], Amplitude, Angle, Timestamp\n");

	/* Loop over all subsweeps */
	for (uint8_t subsweep_idx = 0; subsweep_idx < num_subsweeps; subsweep_idx++)
	{
		fprintf(fileptr, "subsweep %i start\n", subsweep_idx);

		/* Get information about the start point and step length from the sensor config */
		int32_t  start_point = acc_config_subsweep_start_point_get(config, subsweep_idx);
		uint16_t step_length = acc_config_subsweep_step_length_get(config, subsweep_idx);

		/* Get subsweep offset and length from the processing metadata */
		uint16_t subsweep_offset = processing_metadata->subsweep_data_offset[subsweep_idx];
		uint16_t subsweep_length = processing_metadata->subsweep_data_length[subsweep_idx];

		/* Loop over all points in subsweep */
		for (uint16_t point_idx = 0; point_idx < subsweep_length; point_idx++)
		{
			/* Print the point distance, in meters */
			float    distance       = acc_processing_points_to_meter(start_point + point_idx * step_length);
			uint16_t point_in_sweep = subsweep_offset + point_idx;
			fprintf(fileptr, "%" PRIfloat ", [", ACC_LOG_FLOAT_TO_INTEGER(distance));

			/* Accumulate subtracted IQ values across sweeps in this frame */
			float diff_real_acc = 0.0f;
			float diff_imag_acc = 0.0f;

			// Loop over all sweeps in sweeps_per_frame */
			for (uint16_t sweep_idx = 0; sweep_idx < sweeps_per_frame; sweep_idx++)
			{
				uint16_t point_offset = sweep_idx * sweep_length + point_in_sweep;

				
				float diff_real = (float)frame[point_offset].real - (baseline->real[point_in_sweep]);
				float diff_imag = (float)frame[point_offset].imag - (baseline->imag[point_in_sweep]);

				diff_real_acc += diff_real;
				diff_imag_acc += diff_imag;

				//round before logging
				int32_t out_real = (int32_t)lroundf(diff_real);
				int32_t out_imag = (int32_t)lroundf(diff_imag);
				char    sign     = '+';

				if (out_imag < 0)
				{
					sign     = '-';
					out_imag = -out_imag;
				}

				/* Print subtracted IQ point */
				fprintf(fileptr, "%" PRIi32 "%c%" PRIi32 "i%s",
				        out_real, sign, out_imag,
				        ((sweep_idx + 1 == sweeps_per_frame) ? "" : ", "));
			}
			
			/* Calculate amplitude from the coherent mean of the subtracted sweeps */
			float    mean_real    = diff_real_acc / (float)sweeps_per_frame;
			float    mean_imag    = diff_imag_acc / (float)sweeps_per_frame;
			uint32_t iq_point_abs = (uint32_t)lroundf(sqrtf(mean_real * mean_real + mean_imag * mean_imag));
			if (clock_gettime(CLOCK_MONOTONIC, &timestamp) != 0)
			{
				printf("current timestamp fail\n");
			}
			struct timespec temp = getElapsedTime(start_time, timestamp);
			double          time = temp.tv_sec + (temp.tv_nsec / 1000000000.0);

			// float angle = baseline->phase_angle[point_idx];
			float base_angle = baseline->phase_angle[point_idx];
			/* Print the point absolute value and timestamp */
			fprintf(fileptr, "], %5" PRIu32 ", %5i, %5.9fs\n", iq_point_abs, base_angle, time);
		}

		fprintf(fileptr, "subsweep %i end\n", subsweep_idx);
	}

	fprintf(fileptr, "END:Distance(m), [Frame], Amplitude, Angle, Timestamp\n");
}


struct timespec getElapsedTime(struct timespec start, struct timespec end) {
	struct timespec temp;
	if ((end.tv_nsec - start.tv_nsec) < 0) {
        temp.tv_sec = end.tv_sec - start.tv_sec - 1;
        temp.tv_nsec = 1000000000L + end.tv_nsec - start.tv_nsec;
    } else {
        temp.tv_sec = end.tv_sec - start.tv_sec;
        temp.tv_nsec = end.tv_nsec - start.tv_nsec;
    }
	return temp;
}



static void cleanup(acc_config_t *config, acc_processing_t *processing, acc_sensor_t *sensor, void *buffer)
{
	acc_hal_integration_sensor_disable(SENSOR_ID);
	acc_hal_integration_sensor_supply_off(SENSOR_ID);

	if (sensor != NULL)
	{
		acc_sensor_destroy(sensor);
	}

	if (processing != NULL)
	{
		acc_processing_destroy(processing);
	}

	if (config != NULL)
	{
		acc_config_destroy(config);
	}

	if (buffer != NULL)
	{
		acc_integration_mem_free(buffer);
	}

	if (fileptrMeasure != NULL)
	{
		fclose(fileptrMeasure);
		fileptrMeasure = NULL;
	}
	if (fileptrBaseline != NULL)
	{
		fclose(fileptrBaseline);
		fileptrBaseline = NULL;
	}
}
